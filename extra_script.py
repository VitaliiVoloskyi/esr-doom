# PlatformIO extra script: `pio run -t upload_wad` flashes wad/packed.bin
# (made by tools/pack_wad.py) into the "wad" partition of partitions.csv.
# Flash it once; firmware uploads do not touch it.
import csv
import os

Import("env")  # noqa: F821  (provided by PlatformIO)


def wad_partition_offset(project_dir):
    with open(os.path.join(project_dir, "partitions.csv")) as f:
        rows = (r for r in csv.reader(f) if r and not r[0].lstrip().startswith("#"))
        for row in rows:
            cols = [c.strip() for c in row]
            if cols[0] == "wad":
                return int(cols[3], 0), int(cols[4], 0)
    raise RuntimeError("no 'wad' partition in partitions.csv")


def upload_wad(source, target, env):
    project_dir = env.subst("$PROJECT_DIR")
    wad = os.path.join(project_dir, "wad", "packed.bin")
    if not os.path.isfile(wad):
        print("\nNo wad/packed.bin. Make it first, e.g.:\n"
              "    python3 tools/pack_wad.py path/to/freedoom1.wad\n")
        env.Exit(1)
    offset, size = wad_partition_offset(project_dir)
    if os.path.getsize(wad) > size:
        print("\nwad/packed.bin (%d bytes) is larger than the wad partition (%d bytes)\n"
              % (os.path.getsize(wad), size))
        env.Exit(1)
    env.AutodetectUploadPort()
    cmd = [
        '"$PYTHONEXE"', '"$UPLOADER"',
        "--chip", "esp32s3",
        "--port", '"$UPLOAD_PORT"',
        "--baud", "$UPLOAD_SPEED",
        "write_flash", "-z", hex(offset), '"%s"' % wad,
    ]
    return env.Execute(" ".join(cmd))


env.AddCustomTarget(  # noqa: F821
    name="upload_wad",
    dependencies=None,
    actions=[upload_wad],
    title="Upload WAD",
    description="Flash wad/packed.bin into the 'wad' flash partition",
)
