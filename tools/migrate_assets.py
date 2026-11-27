"""Migrate project assets in place, or report the same plan with no writes."""
import argparse
from collections import Counter
import copy
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import sys
import uuid
import xml.etree.ElementTree as ET

MODEL_EXTENSIONS = {".obj", ".dae", ".fbx", ".gltf", ".glb", ".ply", ".stl", ".3ds"}
TEXTURE_EXTENSIONS = {".dds", ".png", ".tga", ".jpg", ".jpeg", ".jpe", ".jfif", ".bmp", ".dib",
                      ".psd", ".gif", ".hdr", ".pic", ".pnm", ".ppm", ".pgm"}
IGNORED = {"temp", "debug", "release", "x64", "intermediate", "validationoutput"}
DAE_NAMESPACE = "http://www.collada.org/2005/11/COLLADASchema"
ET.register_namespace("", DAE_NAMESPACE)


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def json_bytes(value):
    return (json.dumps(value, ensure_ascii=False, indent=2) + "\n").encode()


def walk(root):
    for directory, folders, names in os.walk(root):
        folders[:] = [folder for folder in folders if not folder.startswith(".") and folder.lower() not in IGNORED]
        for name in names:
            yield Path(directory) / name


def digest(data):
    return hashlib.sha256(data).hexdigest()


class Migration:
    def __init__(self, root, apply):
        self.root = root.resolve()
        self.apply = apply
        self.pending = {}
        self.report = Counter()
        self.skipped = []
        self.resources = {}
        self.by_source = {}
        self.materials = {}
        self.failed_materials = set()
        self.files = list(walk(self.root))
        projects = [path for path in self.files if path.parent == self.root and path.suffix == ".lsproject"]
        self.texture_folders = [self.root / path for project in projects
                                for path in read_json(project).get("textureSearchPaths", [])]
        for path in self.files:
            if path.suffix.lower() == ".lsres":
                document = read_json(path)
                uid = document["uid"]
                if uid in self.resources:
                    raise ValueError(f"duplicate UID: {path}, {self.resources[uid]}")
                self.resources[uid] = path
                source = document["data"].get("source")
                if source:
                    self.by_source[(document["type"], source)] = "uid:" + uid

    def relative(self, path):
        return path.relative_to(self.root).as_posix()

    def skip(self, path, reason):
        self.skipped.append({"file": str(path), "reason": str(reason)})

    def exists(self, path):
        return path in self.pending or path.is_file()

    def stage(self, path, data):
        if path.is_file() and path.read_bytes() == data:
            return
        self.pending[path] = data

    def asset(self, path, kind, data):
        if self.exists(path):
            current = read_json(path) if path not in self.pending else json.loads(self.pending[path])
            if current["type"] != kind:
                raise ValueError(f"{path}: existing resource has incompatible type")
            self.report[kind + " reused"] += 1
            return "uid:" + current["uid"]
        uid = uuid.uuid5(uuid.NAMESPACE_URL, f"LSEngine:{kind}:{self.relative(path).casefold()}").hex
        if uid in self.resources:
            self.report[kind + " reused"] += 1
            return "uid:" + uid
        document = {"version": 2, "type": kind, "uid": uid, "data": data}
        self.stage(path, json_bytes(document))
        self.resources[uid] = path
        self.report[kind + " created"] += 1
        return "uid:" + uid

    def locate(self, reference, origin, textures=False):
        reference = Path(reference)
        for folder in (self.root, origin, *(self.texture_folders if textures else [])):
            path = (folder / reference).resolve()
            if path.is_file():
                return path
        raise FileNotFoundError(reference)

    def copy_texture(self, source):
        if source.is_relative_to(self.root):
            return source
        data = source.read_bytes()
        destination = self.root / "Assets/Imported/Textures" / (digest(data)[:16] + source.suffix.lower())
        self.stage(destination, data)
        return destination

    def texture(self, source):
        self.report["Texture found"] += 1
        local = self.copy_texture(source)
        relative = self.relative(local)
        key = ("Texture", relative)
        if key not in self.by_source:
            name = source.stem
            self.by_source[key] = self.asset(local.with_suffix(local.suffix + ".lsres"), "Texture",
                                             {"name": name, "source": relative})
        return self.by_source[key]

    def material_reference(self, reference, owner):
        if reference.startswith("uid:"):
            return reference
        path = (self.root / reference).resolve()
        if path in self.materials and path not in self.failed_materials:
            return self.materials[path]
        if path.suffix.lower() == ".lsres" and path.is_file():
            return "uid:" + read_json(path)["uid"]
        raise ValueError(f"{owner}: unresolved material {reference}")

    def rewrite_material(self, data, owner):
        data = copy.deepcopy(data)
        if "parent" in data:
            data["parent"] = self.material_reference(data["parent"], owner)
        for section in [data, data.get("surface", {}), data.get("overrides", {})]:
            for field in ("albedo", "normal", "orm", "emissive"):
                reference = section.get(field)
                if reference and not reference.startswith("uid:"):
                    section[field] = self.texture(self.locate(reference, owner.parent, True))
        surface = data.get("surface", {})
        shader = surface.get("shader")
        if shader and Path(shader).is_absolute():
            original = Path(shader).resolve()
            if not original.is_relative_to(self.root):
                raise ValueError(f"external shader {shader}; includes need an explicit project import")
            surface["shader"] = self.relative(original)
        return data

    def migrate_materials(self):
        originals = {}
        for path in self.files:
            if path.suffix.lower() != ".lsmaterial":
                continue
            self.report["Material found"] += 1
            try:
                document = read_json(path)
                if document["version"] != 1:
                    raise ValueError("unsupported legacy material version")
                originals[path] = document["material"]
                destination = self.material_destination(path)
                self.materials[path] = "uid:" + (read_json(destination)["uid"] if destination.exists() else
                                                 uuid.uuid5(uuid.NAMESPACE_URL, f"LSEngine:Material:{self.relative(destination).casefold()}").hex)
            except (ValueError, OSError, KeyError) as error:
                self.failed_materials.add(path)
                self.skip(path, error)
        converted = {}
        for path, material in originals.items():
            try:
                converted[path] = self.rewrite_material(material, path)
            except (ValueError, OSError, KeyError) as error:
                self.failed_materials.add(path)
                self.skip(path, error)
        def valid_chain(path, parents):
            if path in self.failed_materials:
                return False
            if path in parents:
                return False
            parent = originals.get(path, {}).get("parent", "")
            if not parent or parent.startswith("uid:") or parent.lower().endswith(".lsres"):
                return True
            return valid_chain((self.root / parent).resolve(), parents | {path})
        for path, material in converted.items():
            if not valid_chain(path, set()):
                self.failed_materials.add(path)
                self.skip(path, "parent could not be migrated or inheritance is cyclic")
                continue
            self.asset(self.material_destination(path), "Material", material)

    def material_destination(self, path):
        destination = path.with_suffix(".lsres")
        if destination.is_file() and read_json(destination).get("type") != "Material":
            return path.with_name(path.stem + ".material.lsres")
        return destination

    def model(self, source, bake_nodes=True, destination=None, extra_search=(), metadata=None):
        self.report["StaticMesh found"] += 1
        if destination is None and source.is_relative_to(self.root):
            local = source
        elif destination is None:
            local = self.root / "Assets/Imported/Models" / digest(source.read_bytes())[:16] / source.name
        else:
            local = destination
        suffix = source.suffix.lower()
        relative = self.relative(local)
        key = ("StaticMesh", relative)
        if key in self.by_source:
            self.report["StaticMesh reused"] += 1
            return self.by_source[key]

        def dependency(value, from_folder):
            for folder in (from_folder, self.root, *extra_search, *self.texture_folders):
                candidate = (folder / value).resolve()
                if candidate.is_file():
                    return candidate
            raise FileNotFoundError(f"{source.name}: {value}")

        if suffix == ".obj":
            model_text = source.read_text(encoding="utf-8-sig", errors="replace")
            for name in re.findall(r"^mtllib\s+([^\r\n]+)", model_text, re.MULTILINE):
                try:
                    library = dependency(name.strip(), source.parent)
                except FileNotFoundError:
                    self.skip(source, f"missing MTL {name}; geometry imported with its fallback material")
                    if local != source:
                        model_text = model_text.replace("mtllib " + name, "# missing mtllib " + name)
                    continue
                library_text = library.read_text(encoding="utf-8-sig", errors="replace")
                replacement = []
                for line in library_text.splitlines():
                    match = re.match(r"^\s*(map_\S+|bump|disp|norm)\s+(.+)$", line, re.I)
                    if match:
                        field, texture_name = match.groups()
                        try:
                            texture = dependency(texture_name.strip(), library.parent)
                        except FileNotFoundError:
                            self.skip(library, f"missing {field} image {texture_name}; retained material fallback")
                            if local != source:
                                line = "# missing " + line
                            replacement.append(line)
                            continue
                        if local != source:
                            copied = self.copy_texture(texture)
                            line = field + " " + Path(os.path.relpath(copied, local.parent)).as_posix()
                    replacement.append(line)
                if local != source:
                    copied_mtl = local.parent / library.name
                    self.stage(copied_mtl, ("\n".join(replacement) + "\n").encode())
                    model_text = model_text.replace("mtllib " + name, "mtllib " + copied_mtl.name)
            if local != source:
                self.stage(local, model_text.encode())
        elif suffix == ".dae":
            xml = ET.parse(source)
            prefix = "{" + DAE_NAMESPACE + "}"
            for node in xml.findall(f".//{prefix}library_images/{prefix}image/{prefix}init_from"):
                if node.text:
                    value = node.text.removeprefix("file:///")
                    try:
                        texture = dependency(value, source.parent)
                    except FileNotFoundError:
                        if Path(value).name.lower() != "default.png" or not metadata or "importer" not in metadata:
                            raise
                        texture = dependency("default0.png", source.parent)
                        self.report["EI default texture substituted"] += 1
                    if local != source:
                        copied = self.copy_texture(texture)
                        node.text = Path(os.path.relpath(copied, local.parent)).as_posix()
            if local != source:
                self.stage(local, ET.tostring(xml.getroot(), encoding="utf-8", xml_declaration=True))
        elif suffix == ".gltf":
            document = read_json(source)
            for item in document.get("buffers", []) + document.get("images", []):
                uri = item.get("uri", "")
                if not uri or uri.startswith("data:"):
                    continue
                original = dependency(uri, source.parent)
                if local != source:
                    data = original.read_bytes()
                    copied = self.root / "Assets/Imported/Dependencies" / (digest(data)[:16] + original.suffix)
                    self.stage(copied, data)
                    item["uri"] = Path(os.path.relpath(copied, local.parent)).as_posix()
            if local != source:
                self.stage(local, json_bytes(document))
        elif source != local:
            if suffix == ".fbx":
                for companion in walk(source.parent):
                    if companion.suffix.lower() in TEXTURE_EXTENSIONS:
                        self.stage(local.parent / companion.relative_to(source.parent), companion.read_bytes())
            self.stage(local, source.read_bytes())
        descriptor = local.with_suffix(local.suffix + ".lsres")
        data = {"name": source.stem, "source": relative, "bakeNodes": bake_nodes}
        if metadata:
            data.update(metadata)
        reference = self.asset(descriptor, "StaticMesh", data)
        self.by_source[key] = reference
        return reference

    def migrate_scenes(self):
        for path in self.files:
            if path.suffix.lower() != ".json" or ".before-" in path.name or not (
                    {"scenes", "prefabs"} & {part.lower() for part in path.relative_to(self.root).parts[:-1]}):
                continue
            original = read_json(path)
            document = copy.deepcopy(original)
            for entity in document.get("entities", [document]):
                mesh = entity.get("mesh", {})
                try:
                    terrain = entity.get("terrain")
                    if terrain:
                        for section, fields in [(terrain, ("heightmap", "weightmap"))] + [
                                (layer, ("albedo", "normal")) for layer in terrain.get("layers", [])]:
                            for field in fields:
                                reference = section.get(field)
                                if reference:
                                    texture = self.locate(reference, path.parent, True)
                                    self.texture(texture)
                                    # Terrain's CPU builder consumes a portable image filename.
                                    section[field] = self.relative(self.copy_texture(texture))
                    if mesh.get("source") == "model":
                        model = self.locate(mesh["path"], path.parent)
                        reference = self.model(model, bake_nodes=model.suffix.lower() != ".obj")
                        mesh.update(source="asset", path=reference)
                        mesh.pop("id", None)
                    if "materialComponent" in entity:
                        component = entity["materialComponent"]
                        component["asset"] = self.material_reference(component["asset"], path)
                    if "material" in mesh:
                        mesh["material"] = self.rewrite_material(mesh["material"], path)
                except (ValueError, OSError, KeyError) as error:
                    self.skip(path, error)
            if document != original:
                self.stage(path, json_bytes(document))
                self.report["Scenes/prefabs updated"] += 1

    def migrate_loose_assets(self):
        for path in self.files:
            suffix = path.suffix.lower()
            if path.is_relative_to(self.root / "Assets/EvilIslands/Figures"):
                continue
            if path.is_relative_to(self.root / "Assets/Imported") and suffix not in TEXTURE_EXTENSIONS:
                continue
            try:
                if suffix in MODEL_EXTENSIONS and not path.name.endswith("_full.dae"):
                    self.model(path, bake_nodes=suffix != ".obj")
                elif suffix in TEXTURE_EXTENSIONS:
                    self.texture(path)
            except (ValueError, OSError, KeyError, IndexError, ET.ParseError) as error:
                self.skip(path, error)

    def import_evil_islands(self, figures, repacker):
        for folder in sorted(figures.iterdir()):
            if not folder.is_dir():
                continue
            name = folder.name
            destination = self.root / "Assets/EvilIslands/Figures" / name / (name + ".dae")
            known = ("StaticMesh", self.relative(destination))
            if known in self.by_source:
                self.report["StaticMesh found"] += 1
                self.report["StaticMesh reused"] += 1
                continue
            original = folder / (name + ".dae")
            raw = folder / (name + ".lnk")
            metadata = {"importer": "EIrepack", "sourceFigure": name,
                        "sourceIndices": "DAE has no original FIG vertex-index mapping"}
            try:
                if name in {"unhuma", "unhufe", "unorma", "unorfe"}:
                    metadata["nodes"] = ["hp", "bd", "hd", "hr.01"] + [
                        limb + str(part) for limb in ("lh", "rh", "ll", "rl") for part in range(1, 4)
                    ]
                if not original.is_file():
                    if not raw.is_file():
                        self.skip(folder, "no primary DAE or FIG/BON/LNK")
                        continue
                    if not repacker:
                        self.skip(folder, "FIG/BON/LNK conversion requires --repacker")
                        continue
                    original, metadata = self.convert_figure(folder, repacker)
                # Retain all source nodes in the DAE; the existing placed character OBJ assets are independent.
                self.model(original, destination=destination,
                           extra_search=(folder, figures.parent / "textures"), metadata=metadata)
            except (ValueError, OSError, KeyError, IndexError, ET.ParseError) as error:
                self.skip(folder, error)

    def convert_figure(self, folder, repacker):
        import tempfile
        sys.path[:0] = [str(repacker / "Formats"), str(repacker / "Converters")]
        import convert_model
        scratch = Path(tempfile.mkdtemp(prefix="ls-ei-figure-"))
        try:
            for path in folder.iterdir():
                if path.suffix.lower() in {".fig", ".bon", ".lnk"}:
                    shutil.copy2(path, scratch / path.name)
            output = scratch / folder.name
            for figure in sorted(scratch.glob("*.fig")):
                with figure.open("rb") as stream:
                    signature = stream.read(4)
                if signature[:3] != b"FIG":
                    raise ValueError(f"{figure.name}: unsupported legacy FIG signature {signature.hex()}")
            original_reader = convert_model.bon.read_info
            original_geometry = convert_model.create_geometry
            def read_static_position(path):
                if not Path(path).is_file():
                    raise ValueError(f"missing required BON {Path(path).name}")
                positions = original_reader(path)
                return [positions[0]] * 8 if positions and len(positions) != 8 else positions
            def create_static_geometry(data, coefficients):
                if data and data[0] != 8:
                    data = copy.deepcopy(data)
                    for axes in data[13]:
                        for axis in axes:
                            axis[:] = [axis[0]] * 8
                return original_geometry(data, coefficients)
            convert_model.bon.read_info = read_static_position
            convert_model.create_geometry = create_static_geometry
            try:
                result = convert_model.convert_model(str(output), tex_name="default")
            finally:
                convert_model.bon.read_info = original_reader
                convert_model.create_geometry = original_geometry
            generated = output.with_suffix(".dae")
            if result not in (None, 0) or not generated.is_file():
                raise ValueError("EIrepack rejected the FIG/BON/LNK set")
            retained = self.root / "Assets/EvilIslands/Figures" / folder.name / "Source"
            for path in scratch.iterdir():
                if path.suffix.lower() in {".fig", ".bon", ".lnk"}:
                    self.stage(retained / path.name, path.read_bytes())
            # The generated file is read by model() while the temporary directory remains available.
            self.scratch.append(scratch)
            return generated, {"importer": "EIrepack FIG/BON/LNK", "sourceFigure": folder.name,
                               "originalParts": self.relative(retained), "sourceIndices": "Original FIG files retained"}
        except Exception:
            shutil.rmtree(scratch)
            raise

    def verify(self):
        files = set(self.pending) | set(self.resources.values())
        files.update(path for path in self.files if path.suffix == ".json" and ".before-" not in path.name
                     and {"scenes", "prefabs"} & {part.lower() for part in path.relative_to(self.root).parts[:-1]})
        for path in files:
            if path.suffix.lower() not in {".json", ".lsres"}:
                continue
            document = json.loads(self.pending[path]) if path in self.pending else read_json(path)
            def check(value):
                if isinstance(value, str) and value.startswith("uid:"):
                    target = self.resources.get(value[4:])
                    if not target or not self.exists(target):
                        raise ValueError(f"{path}: unresolved {value}")
                elif isinstance(value, dict):
                    for entry in value.values():
                        check(entry)
                elif isinstance(value, list):
                    for entry in value:
                        check(entry)
            check(document)
            if path.suffix == ".lsres" and document["type"] in {"Texture", "StaticMesh"}:
                if not self.exists(self.root / document["data"]["source"]):
                    raise ValueError(f"{path}: missing source")

    def run(self, figures=None, repacker=None, additional_models=()):
        self.scratch = []
        try:
            self.migrate_materials()
            self.migrate_scenes()
            self.migrate_loose_assets()
            for source in additional_models:
                try:
                    self.model(source.resolve(), bake_nodes=source.suffix.lower() != ".obj")
                except (ValueError, OSError, KeyError, IndexError, ET.ParseError) as error:
                    self.skip(source, error)
            if figures:
                self.import_evil_islands(figures, repacker)
            for path in list(self.pending):
                if path.suffix.lower() in TEXTURE_EXTENSIONS and path.is_relative_to(self.root / "Assets/Imported"):
                    self.texture(path)
            self.verify()
            if self.apply:
                self.publish()
            return {"project": str(self.root), "counts": dict(self.report),
                    "plannedWrites": len(self.pending), "skipped": self.skipped}
        finally:
            for path in self.scratch:
                shutil.rmtree(path)

    def publish(self):
        from datetime import datetime
        backup = self.root / ".lsengine/migration-backups" / datetime.now().strftime("%Y%m%d-%H%M%S-%f")
        published = []
        try:
            for path, data in sorted(self.pending.items(), key=lambda entry: entry[0].suffix == ".json"):
                path.parent.mkdir(parents=True, exist_ok=True)
                original = None
                if path.exists():
                    original = backup / path.relative_to(self.root)
                    original.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(path, original)
                temporary = path.with_name(path.name + ".migration-tmp")
                try:
                    temporary.write_bytes(data)
                    temporary.replace(path)
                finally:
                    temporary.unlink(missing_ok=True)
                published.append((path, original))
        except OSError:
            for path, original in reversed(published):
                if original:
                    shutil.copy2(original, path)
                else:
                    path.unlink()
            raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("projects", nargs="+", type=Path)
    parser.add_argument("--apply", action="store_true")
    parser.add_argument("--ei-project", type=Path)
    parser.add_argument("--ei-figures", type=Path)
    parser.add_argument("--repacker", type=Path)
    parser.add_argument("--sample-common", type=Path)
    args = parser.parse_args()
    for root in args.projects:
        if not root.is_dir():
            parser.error(f"Project does not exist: {root}")
        figures = args.ei_figures if args.ei_project and root.resolve() == args.ei_project.resolve() else None
        models = []
        if args.sample_common and (root / "Samples.lsproject").is_file():
            models = [path for path in walk(args.sample_common) if path.suffix.lower() in MODEL_EXTENSIONS]
        report = Migration(root, args.apply).run(figures, args.repacker, models)
        print(json.dumps(report, ensure_ascii=True))


if __name__ == "__main__":
    main()
