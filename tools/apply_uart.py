#!/usr/bin/env python3
"""Apply a version-locked UART integration without redistributing the ADK."""
import argparse, hashlib, json
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
def normalize(data): return data.replace(b"\r\n",b"\n")
def digest(data): return hashlib.sha256(data).hexdigest()
def run(adk_app:Path,apply:bool):
    manifest=json.loads((ROOT/"patches/adk-qcc300x-1.0.167.json").read_text(encoding="utf-8"))
    sink=adk_app/"apps/sink"
    if not sink.is_dir():raise SystemExit(f"Not an ADK app directory: {adk_app}")
    staged=[]
    for entry in manifest["files"]:
        path=sink/entry["path"]
        if not path.is_file():raise SystemExit(f"Missing SDK file: {path}")
        original=path.read_bytes();normalized=normalize(original)
        if digest(normalized)==entry["result_sha256"]:
            print("already applied",entry["path"]);continue
        if digest(normalized)!=entry["base_sha256"]:
            raise SystemExit(f"SDK version/content mismatch: {path}; no files changed")
        lines=normalized.decode("latin1").splitlines(keepends=True)
        base_lines=lines.copy()
        for op in reversed(entry["edits"]):
            replacement=[]
            for item in op["replacement"]:
                if isinstance(item,str):
                    replacement.append(item)
                    continue
                # Reuse the licensed local SDK line and apply only our character edits.
                index=item["base_line"]
                if not op["start"] <= index < op["end"]:
                    raise SystemExit("Invalid source-line reference")
                line=base_lines[index]
                for change in reversed(item["changes"]):
                    start,end=change["start"],change["end"]
                    if not 0 <= start <= end <= len(line):
                        raise SystemExit("Invalid source-line edit")
                    line=line[:start]+change["text"]+line[end:]
                replacement.append(line)
            lines[op["start"]:op["end"]]=replacement
        result="".join(lines).encode("latin1")
        if digest(result)!=entry["result_sha256"]:
            raise SystemExit(f"Patch result failed validation: {path}; no files changed")
        staged.append((path,result.replace(b"\n",b"\r\n") if b"\r\n" in original else result))
        print("validated",entry["path"])
    for filename in manifest["new_files"]:
        src=ROOT/"firmware"/filename
        data=normalize(src.read_bytes());target=sink/filename
        if digest(data)!=manifest["new_files"][filename]:
            raise SystemExit(f"Repository source integrity error: {filename}")
        if target.exists():
            if digest(normalize(target.read_bytes()))!=digest(data):
                raise SystemExit(f"Refusing to overwrite unrelated file: {target}; no files changed")
            print("already applied",filename)
        else:
            staged.append((target,data));print("validated new",filename)
    if apply:
        for path,data in staged:
            if path.exists():
                backup=path.with_name(path.name+".uart-original")
                if not backup.exists():backup.write_bytes(path.read_bytes())
            path.write_bytes(data)
        print(f"Applied {len(staged)} files")
    else:print(f"Dry run OK: {len(staged)} files to change; use --apply to write")
def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--adk-app",required=True,type=Path,help="ADK app directory containing apps/sink")
    choice=parser.add_mutually_exclusive_group()
    choice.add_argument("--check",action="store_true")
    choice.add_argument("--apply",action="store_true")
    args=parser.parse_args()
    run(args.adk_app.resolve(),args.apply)
if __name__=="__main__":main()
