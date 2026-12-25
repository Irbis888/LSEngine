param(
    [Parameter(Mandatory)]
    [string]$OutputDirectory,

    [Parameter(Mandatory)]
    [string]$BuildId,

    [Parameter(Mandatory)]
    [ValidatePattern('^[0-9a-f]{40}$')]
    [string]$CommitSha
)

$ErrorActionPreference = 'Stop'
$repositoryPath = Split-Path -Parent $PSScriptRoot
$buildPath = Join-Path $repositoryPath 'Chapter 9 Texturing/Try2/x64/Release'
$exePath = Join-Path $buildPath 'Try2.exe'
$pdbPath = Join-Path $buildPath 'Try2.pdb'
foreach ($requiredPath in $exePath, $pdbPath) {
    if (!(Test-Path -LiteralPath $requiredPath -PathType Leaf) -or (Get-Item -LiteralPath $requiredPath).Length -eq 0) {
        throw "Required build output is missing or empty: '$requiredPath'."
    }
}

if (!('LSEngine.ReleaseDebugIndex' -as [type])) {
    Add-Type @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;

namespace LSEngine
{
    public static class ReleaseDebugIndex
    {
        // Windows SYMSRV_INDEX_INFOW structure.
        [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
        public struct IndexInfo
        {
            public uint SizeOfStruct;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 261)]
            public string File;
            public int Stripped;
            public uint Timestamp;
            public uint Size;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 261)]
            public string DbgFile;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 261)]
            public string PdbFile;
            public Guid Guid;
            public uint Signature;
            public uint Age;
        }

        [DllImport("dbghelp.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
        private static extern bool SymSrvGetFileIndexInfoW(string path, ref IndexInfo info, uint flags);

        public static IndexInfo Read(string path)
        {
            var info = new IndexInfo { SizeOfStruct = (uint)Marshal.SizeOf(typeof(IndexInfo)) };
            if (!SymSrvGetFileIndexInfoW(path, ref info, 0))
            {
                throw new Win32Exception(Marshal.GetLastWin32Error(), "Could not read the debug index of " + path);
            }
            return info;
        }
    }
}
'@
}
$exeIndex = [LSEngine.ReleaseDebugIndex]::Read($exePath)
$pdbIndex = [LSEngine.ReleaseDebugIndex]::Read($pdbPath)
if ($exeIndex.Guid -eq [Guid]::Empty -or $exeIndex.Guid -ne $pdbIndex.Guid -or $exeIndex.Age -ne $pdbIndex.Age) {
    throw "The linker PDB does not match Try2.exe: '$pdbPath'."
}

$outputPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
[IO.Directory]::CreateDirectory($outputPath) | Out-Null
$gamePath = Join-Path $outputPath 'LSEngine-win-x64.zip'
$symbolsPath = Join-Path $outputPath 'LSEngine-win-x64-symbols.zip'
$packageId = [Guid]::NewGuid().ToString('N')
$temporaryGame = Join-Path $outputPath "game-$packageId.zip"
$temporarySymbols = Join-Path $outputPath "symbols-$packageId.zip"

Add-Type -AssemblyName System.IO.Compression.FileSystem
try {
    & (Join-Path $PSScriptRoot 'PackageBallField.ps1') -OutputPath $temporaryGame | Out-Null
    $gameArchive = [IO.Compression.ZipFile]::OpenRead($temporaryGame)
    try {
        $gameMetadata = $gameArchive.GetEntry('build-info.json')
        $metadataReader = [IO.StreamReader]::new($gameMetadata.Open())
        try {
            $metadata = $metadataReader.ReadToEnd() | ConvertFrom-Json
        } finally {
            $metadataReader.Dispose()
        }
        if ($metadata.buildId -cne $BuildId -or $metadata.commitSha -cne $CommitSha) {
            throw "Game build metadata does not match the requested build '$BuildId' at '$CommitSha'."
        }

        $symbolsArchive = [IO.Compression.ZipFile]::Open($temporarySymbols, 'Create')
        try {
            [IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $symbolsArchive, $pdbPath, 'Try2.pdb', 'Optimal') | Out-Null

            $source = $gameMetadata.Open()
            try {
                $destination = $symbolsArchive.CreateEntry('build-info.json').Open()
                try {
                    $source.CopyTo($destination)
                } finally {
                    $destination.Dispose()
                }
            } finally {
                $source.Dispose()
            }
        } finally {
            $symbolsArchive.Dispose()
        }
    } finally {
        $gameArchive.Dispose()
    }

    foreach ($archive in @(
        @{ TemporaryPath = $temporaryGame; FinalPath = $gamePath }
        @{ TemporaryPath = $temporarySymbols; FinalPath = $symbolsPath }
    )) {
        if ([IO.File]::Exists($archive.FinalPath)) {
            [IO.File]::Replace($archive.TemporaryPath, $archive.FinalPath, [NullString]::Value)
        } else {
            [IO.File]::Move($archive.TemporaryPath, $archive.FinalPath)
        }
    }
} finally {
    [IO.File]::Delete($temporaryGame)
    [IO.File]::Delete($temporarySymbols)
}

Get-Item -LiteralPath $gamePath, $symbolsPath
