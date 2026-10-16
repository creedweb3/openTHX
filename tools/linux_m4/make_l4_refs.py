"""Windows references for test L4 (tools/linux_m4/run_l4.sh), made on Windows
in the kit of tools/make_reference.py (captures/reference).

The live engine starts an app's THX instance on its first audible 480-frame
block; test_offline.exe processes from the first frame. So each signal is
written without its leading silent blocks (l4/in/<signal>.f32) and rendered
by the kit's test_offline.exe with the real DLL (l4/out/<signal>.<mode>.f32),
in THX Spatial Audio and crisp (the device settings as stream settings).

Usage (Windows): py tools\\linux_m4\\make_l4_refs.py
"""
import array
import pathlib
import subprocess

KIT = pathlib.Path(__file__).resolve().parents[2] / "captures" / "reference"
MODES = {"spatial": ("spatial.pb", "device.pb", "comm.pb"), "crisp": ("device.pb", "device.pb", "comm.pb")}


def main():
    (KIT / "l4" / "in").mkdir(parents=True, exist_ok=True)
    (KIT / "l4" / "out").mkdir(parents=True, exist_ok=True)
    channels = {}  # from the kit's cases: "test_offline.exe in/<signal>.f32 <channels> ..."
    for line in (KIT / "cases.txt").read_text().splitlines():
        args = line.split("|")[-1].split()
        if len(args) > 2 and args[0] == "test_offline.exe" and args[1].startswith("in/"):
            channels[args[1][3:-4]] = int(args[2])
    for sig, ch in channels.items():
        x = array.array("I")
        x.frombytes((KIT / "in" / f"{sig}.f32").read_bytes())
        block = 480 * ch
        first = next((i for i, v in enumerate(x) if v), len(x)) // block * block
        (KIT / "l4" / "in" / f"{sig}.f32").write_bytes(x[first:].tobytes())
        for mode, blobs in MODES.items():
            out = f"l4/out/{sig}.{mode}.f32"
            subprocess.run([str(KIT / "test_offline.exe"), f"l4/in/{sig}.f32", str(ch), out, *blobs], cwd=KIT, check=True,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            print(f"{sig}.{mode}: {first // block} silent blocks dropped, {out}")


if __name__ == "__main__":
    main()
