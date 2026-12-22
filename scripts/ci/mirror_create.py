import json
import os
from pathlib import Path
import re
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from release_readback import regular_files


def aws(*args):
    return subprocess.run(["aws", "s3api", *args], capture_output=True, text=True)


def create(tag, directory):
    files = regular_files(directory)
    if any(not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]*", name) for name, _ in files):
        raise ValueError("create-only mirror requires flat release asset names")
    model = aws("put-object", "--generate-cli-skeleton", "input")
    model.check_returncode()
    options = json.loads(model.stdout)
    if not isinstance(options, dict) or "IfNoneMatch" not in options:
        raise ValueError("AWS CLI must support PutObject IfNoneMatch")
    destination = ("--bucket", os.environ["R2_BUCKET"], "--endpoint-url",
                   f"https://{os.environ['R2_ACCOUNT_ID']}.r2.cloudflarestorage.com")
    objects = aws("list-objects-v2", *destination, "--prefix", f"{tag}/", "--output", "json")
    objects.check_returncode()
    keys = {f"{tag}/{name}" for name, _ in files}
    if any(entry["Key"] not in keys for entry in json.loads(objects.stdout).get("Contents", [])):
        raise ValueError(f"unexpected object in immutable mirror prefix: {tag}")
    for name, path in files:
        result = aws("put-object", *destination, "--key", f"{tag}/{name}", "--body", path,
                     "--if-none-match", "*")
        if result.returncode == 0:
            continue
        if result.returncode not in (254, 255) or not re.match(
            r"An error occurred \((PreconditionFailed|412)\) when calling the PutObject operation:",
            result.stderr.strip(),
        ):
            raise ValueError(f"mirror conditional create failed: {tag}/{name} (AWS CLI exit {result.returncode})")


if __name__ == "__main__":
    try:
        create(sys.argv[1], Path(sys.argv[2]))
    except (OSError, KeyError, TypeError, AttributeError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f"mirror create-only upload: {error}")
