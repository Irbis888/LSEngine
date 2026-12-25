#include <windows.h>
#include <dbghelp.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#pragma comment(lib, "dbghelp.lib")

namespace
{
    struct Image
    {
        DWORD64 base;
        DWORD size;
        const char* mapped;
        std::wstring name;
    };

    std::vector<char> dump;
    std::vector<Image> images;
    const MINIDUMP_THREAD* thread = nullptr;

    bool DumpContains(ULONG64 offset, ULONG64 size)
    {
        return offset <= dump.size() && size <= dump.size() - offset;
    }

    template<typename Stream>
    const Stream* ReadStream(MINIDUMP_STREAM_TYPE type, ULONG& size)
    {
        if (!DumpContains(0, sizeof(MINIDUMP_HEADER)))
        {
            throw std::runtime_error("Missing minidump header");
        }
        const auto* header = reinterpret_cast<const MINIDUMP_HEADER*>(dump.data());
        const ULONG64 directorySize = static_cast<ULONG64>(header->NumberOfStreams) * sizeof(MINIDUMP_DIRECTORY);
        if (header->Signature != MINIDUMP_SIGNATURE || !DumpContains(header->StreamDirectoryRva, directorySize))
        {
            throw std::runtime_error("Invalid minidump stream directory");
        }
        const auto* directories = reinterpret_cast<const MINIDUMP_DIRECTORY*>(dump.data() + header->StreamDirectoryRva);
        for (ULONG index = 0; index < header->NumberOfStreams; ++index)
        {
            const auto& directory = directories[index];
            if (directory.StreamType == type)
            {
                size = directory.Location.DataSize;
                if (size >= sizeof(Stream) && DumpContains(directory.Location.Rva, size))
                {
                    return reinterpret_cast<const Stream*>(dump.data() + directory.Location.Rva);
                }
                break;
            }
        }
        throw std::runtime_error("Missing or short minidump stream");
    }

    BOOL CALLBACK ReadMemory(HANDLE, DWORD64 address, PVOID destination, DWORD size, LPDWORD bytesRead)
    {
        const auto& stack = thread->Stack;
        if (address >= stack.StartOfMemoryRange &&
            address - stack.StartOfMemoryRange + size <= stack.Memory.DataSize)
        {
            const auto offset = stack.Memory.Rva + address - stack.StartOfMemoryRange;
            if (DumpContains(offset, size))
            {
                memcpy(destination, dump.data() + offset, size);
                *bytesRead = size;
                return TRUE;
            }
        }
        for (const auto& image : images)
        {
            if (address >= image.base && address - image.base + size <= image.size)
            {
                memcpy(destination, image.mapped + (address - image.base), size);
                *bytesRead = size;
                return TRUE;
            }
        }
        *bytesRead = 0;
        return FALSE;
    }

    const Image* ImageAt(DWORD64 address)
    {
        const auto image = std::find_if(images.begin(), images.end(), [address](const Image& candidate)
        {
            return address >= candidate.base && address - candidate.base < candidate.size;
        });
        return image != images.end() ? &*image : nullptr;
    }

    PVOID CALLBACK ReadFunctionTable(HANDLE, DWORD64 address)
    {
        const auto* image = ImageAt(address);
        if (!image)
        {
            return nullptr;
        }
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image->mapped);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image->mapped + dos->e_lfanew);
        const auto directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
        if (!directory.VirtualAddress || directory.VirtualAddress + directory.Size > image->size)
        {
            return nullptr;
        }
        const auto* begin = reinterpret_cast<const RUNTIME_FUNCTION*>(image->mapped + directory.VirtualAddress);
        const auto* end = begin + directory.Size / sizeof(RUNTIME_FUNCTION);
        const auto relative = static_cast<DWORD>(address - image->base);
        const auto entry = std::upper_bound(begin, end, relative, [](DWORD value, const RUNTIME_FUNCTION& function)
        {
            return value < function.BeginAddress;
        });
        if (entry == begin || relative >= (entry - 1)->EndAddress)
        {
            return nullptr;
        }
        return const_cast<RUNTIME_FUNCTION*>(entry - 1);
    }

    SYMSRV_INDEX_INFOW DebugIndex(const std::filesystem::path& file)
    {
        SYMSRV_INDEX_INFOW index{};
        index.sizeofstruct = sizeof(index);
        if (!SymSrvGetFileIndexInfoW(file.c_str(), &index, 0))
        {
            throw std::runtime_error("Could not read the file debug index");
        }
        return index;
    }
}

int wmain(int argc, wchar_t** argv)
{
    try
    {
        if (argc != 7)
        {
            throw std::runtime_error("Usage: CrashStackCheck <dump> <exe> <pdb> <function> <file> <line>");
        }
        const auto executable = std::filesystem::absolute(argv[2]);
        const auto symbols = std::filesystem::absolute(argv[3]);
        const std::wstring_view expectedFunction = argv[4];
        const auto expectedFile = std::filesystem::path(argv[5]).filename();
        const auto expectedLine = std::stoul(argv[6]);
        const auto exeIndex = DebugIndex(executable);
        const auto pdbIndex = DebugIndex(symbols);
        if (exeIndex.guid == GUID{} || exeIndex.guid != pdbIndex.guid || exeIndex.age != pdbIndex.age)
        {
            throw std::runtime_error("PDB GUID or age does not match the release EXE");
        }

        std::ifstream input(std::filesystem::path(argv[1]), std::ios::binary);
        if (!input)
        {
            throw std::runtime_error("Could not open the dump file");
        }
        dump.assign(std::istreambuf_iterator<char>(input), {});
        ULONG streamSize = 0;
        const auto* exception = ReadStream<MINIDUMP_EXCEPTION_STREAM>(ExceptionStream, streamSize);
        const auto* threads = ReadStream<MINIDUMP_THREAD_LIST>(ThreadListStream, streamSize);
        if (threads->NumberOfThreads > (streamSize - offsetof(MINIDUMP_THREAD_LIST, Threads)) / sizeof(MINIDUMP_THREAD))
        {
            throw std::runtime_error("Truncated minidump thread list");
        }
        const auto* modules = ReadStream<MINIDUMP_MODULE_LIST>(ModuleListStream, streamSize);
        if (modules->NumberOfModules > (streamSize - offsetof(MINIDUMP_MODULE_LIST, Modules)) / sizeof(MINIDUMP_MODULE))
        {
            throw std::runtime_error("Truncated minidump module list");
        }
        const auto* system = ReadStream<MINIDUMP_SYSTEM_INFO>(SystemInfoStream, streamSize);
        if (system->ProcessorArchitecture != PROCESSOR_ARCHITECTURE_AMD64)
        {
            throw std::runtime_error("Expected a Windows x64 minidump");
        }
        for (ULONG index = 0; index < threads->NumberOfThreads; ++index)
        {
            if (threads->Threads[index].ThreadId == exception->ThreadId)
            {
                thread = &threads->Threads[index];
                break;
            }
        }
        if (!thread || exception->ThreadContext.DataSize < sizeof(CONTEXT) ||
            !DumpContains(exception->ThreadContext.Rva, sizeof(CONTEXT)))
        {
            throw std::runtime_error("Missing crash thread or AMD64 context");
        }
        CONTEXT context{};
        memcpy(&context, dump.data() + exception->ThreadContext.Rva, sizeof(context));
        std::wcout << L"Exception 0x" << std::hex << exception->ExceptionRecord.ExceptionCode
                   << L", crashed thread " << std::dec << exception->ThreadId << L'\n';

        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_EXACT_SYMBOLS | SYMOPT_FAIL_CRITICAL_ERRORS);
        const HANDLE process = GetCurrentProcess();
        if (!SymInitializeW(process, symbols.parent_path().c_str(), FALSE))
        {
            throw std::runtime_error("Could not initialize the symbol handler");
        }
        wchar_t systemDirectory[MAX_PATH]{};
        GetSystemDirectoryW(systemDirectory, ARRAYSIZE(systemDirectory));
        DWORD64 engineBase = 0;
        for (ULONG index = 0; index < modules->NumberOfModules; ++index)
        {
            const auto& module = modules->Modules[index];
            if (!DumpContains(module.ModuleNameRva, sizeof(ULONG)))
            {
                throw std::runtime_error("Missing name of a module in the dump");
            }
            const auto* moduleName = reinterpret_cast<const MINIDUMP_STRING*>(dump.data() + module.ModuleNameRva);
            if (moduleName->Length % sizeof(wchar_t) != 0 ||
                !DumpContains(static_cast<ULONG64>(module.ModuleNameRva) + offsetof(MINIDUMP_STRING, Buffer),
                    moduleName->Length))
            {
                throw std::runtime_error("Truncated module name in the dump");
            }
            const auto name = std::filesystem::path(
                std::wstring_view(moduleName->Buffer, moduleName->Length / sizeof(wchar_t))).filename();
            std::filesystem::path path;
            if (_wcsicmp(name.c_str(), L"Try2.exe") == 0)
            {
                if (module.CvRecord.DataSize < 24 || !DumpContains(module.CvRecord.Rva, 24))
                {
                    throw std::runtime_error("Missing CodeView identity for Try2.exe in the dump");
                }
                const auto* codeView = dump.data() + module.CvRecord.Rva;
                if (memcmp(codeView, "RSDS", 4) != 0 ||
                    memcmp(codeView + 4, &exeIndex.guid, sizeof(GUID)) != 0 ||
                    memcmp(codeView + 20, &exeIndex.age, sizeof(DWORD)) != 0 ||
                    module.TimeDateStamp != exeIndex.timestamp)
                {
                    throw std::runtime_error("Try2.exe in dump differs from the release EXE");
                }
                engineBase = module.BaseOfImage;
                path = executable;
            }
            else if (_wcsicmp(name.c_str(), L"KERNELBASE.dll") == 0 ||
                _wcsicmp(name.c_str(), L"kernel32.dll") == 0 || _wcsicmp(name.c_str(), L"ntdll.dll") == 0)
            {
                path = std::filesystem::path(systemDirectory) / name;
                if (DebugIndex(path).timestamp != module.TimeDateStamp)
                {
                    continue;
                }
            }
            else
            {
                continue;
            }
            const auto mapping = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
            if (mapping)
            {
                const auto base = reinterpret_cast<ULONG_PTR>(mapping) & ~static_cast<ULONG_PTR>(3);
                images.push_back({module.BaseOfImage, module.SizeOfImage, reinterpret_cast<const char*>(base), name.native()});
            }
            if (!SymLoadModuleExW(process, nullptr, path.c_str(), nullptr, module.BaseOfImage,
                module.SizeOfImage, nullptr, 0) && module.BaseOfImage == engineBase)
            {
                throw std::runtime_error("Could not load the release EXE in the symbol handler");
            }
        }
        if (!engineBase)
        {
            throw std::runtime_error("Could not verify the dump's Try2 module");
        }
        IMAGEHLP_MODULEW64 engineModule{};
        engineModule.SizeOfStruct = sizeof(engineModule);
        std::error_code fileError;
        if (!SymGetModuleInfoW64(process, engineBase, &engineModule) || engineModule.SymType != SymPdb ||
            !std::filesystem::equivalent(symbols, engineModule.LoadedPdbName, fileError))
        {
            throw std::runtime_error("The symbol handler did not load the supplied PDB");
        }
        std::wcout << L"Confirmed matching EXE, PDB and Try2 module in the dump.\n";

        STACKFRAME64 frame{};
        frame.AddrPC = {context.Rip, 0, AddrModeFlat};
        frame.AddrStack = {context.Rsp, 0, AddrModeFlat};
        frame.AddrFrame = {context.Rsp, 0, AddrModeFlat};
        bool expectedFrameFound = false;
        DWORD64 previous = 0;
        for (unsigned index = 0; index < 24 && frame.AddrPC.Offset != 0; ++index)
        {
            const auto current = frame.AddrPC.Offset;
            const DWORD64 address = current - (index == 0 ? 0 : 1);
            const auto* image = ImageAt(address);
            if (!image)
            {
                break;
            }
            if (current != previous)
            {
                alignas(SYMBOL_INFOW) std::array<char, sizeof(SYMBOL_INFOW) + sizeof(wchar_t) * 1024> buffer{};
                auto* symbol = reinterpret_cast<SYMBOL_INFOW*>(buffer.data());
                symbol->SizeOfStruct = sizeof(SYMBOL_INFOW);
                symbol->MaxNameLen = 1024;
                DWORD64 displacement = 0;
                std::wcout << L"0x" << std::hex << address << L" " << image->name;
                const bool hasSymbol = SymFromAddrW(process, address, &displacement, symbol);
                if (hasSymbol)
                {
                    std::wcout << L" " << symbol->Name << L"+0x" << displacement;
                }
                IMAGEHLP_LINEW64 line{};
                line.SizeOfStruct = sizeof(line);
                DWORD lineDisplacement = 0;
                if (SymGetLineFromAddrW64(process, address, &lineDisplacement, &line))
                {
                    std::wcout << L" [" << line.FileName << L":" << std::dec << line.LineNumber << L"]";
                    const auto file = std::filesystem::path(line.FileName).filename();
                    expectedFrameFound |= image->base == engineBase && hasSymbol &&
                        expectedFunction == symbol->Name && _wcsicmp(expectedFile.c_str(), file.c_str()) == 0 &&
                        line.LineNumber == expectedLine;
                }
                std::wcout << L'\n';
            }
            if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, nullptr, &frame, &context, ReadMemory,
                ReadFunctionTable, SymGetModuleBase64, nullptr))
            {
                break;
            }
            previous = current;
        }
        SymCleanup(process);
        if (!expectedFrameFound)
        {
            std::wcerr << L"FAIL: expected frame was not found: " << expectedFunction << L" ["
                       << expectedFile.c_str() << L":" << std::dec << expectedLine << L"]\n";
            return 2;
        }
        std::wcout << L"PASS: " << expectedFunction << L" ["
                   << expectedFile.c_str() << L":" << std::dec << expectedLine << L"]\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
