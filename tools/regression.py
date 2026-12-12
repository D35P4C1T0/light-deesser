"""Check each native plugin render against its SHA-256 digest."""
from array import array
import hashlib
import math
from pathlib import Path
import random
import subprocess
import sys
import tempfile


def check(probe, plugin, folder, index, expected, audio, rate, channels, block, args):
    source = folder / "in.raw"
    output = folder / "out.raw"
    source.write_bytes(audio.tobytes())
    cmd = [probe, plugin, source, output, rate, channels, block, 32, 1, *args]
    log = subprocess.check_output(list(map(str, cmd)), text=True)
    data = output.read_bytes()
    if "latency 70\n" not in log or len(data) != len(audio) * 4:
        raise AssertionError(f"Unexpected latency or output size for {args}: {log}")
    digest = hashlib.sha256(data).hexdigest()
    if digest != expected:
        raise AssertionError(f"Case {index} ({rate} Hz, {channels} ch, block {block}) "
                             f"expected {expected}, got {digest}")
    return len(audio)


def cases():
    rng = random.Random(12)
    noise = array("f", (rng.gauss(0, .35) for _ in range(192000)))
    for quality in range(4):
        args = [f"168384735={quality / 3}"]
        yield (noise, 48000, 2, 256, args)
        tail = noise[:12000] + array("f", [0]) * 20000
        yield (tail, 48000, 2, 64, args)
    for rate in [32000, 44100, 48000, 88200, 96000, 192000]:
        tone = array("f", (.2*math.sin(2*math.pi*220*i/rate) +
                           .4*math.sin(2*math.pi*6100*i/rate) for i in range(24001)))
        yield (tone, rate, 1, 127, [])
    for change in ["1652125811=1", "2559=0", "719403620=.5", "719403620=1",
                   "168384735=1", "168384735=0", "77372=.25 1072382024=.65",
                   "355809299=.75 432862497=.25 268176179=.32 1250789729=0"]:
        yield (noise[:44000], 48000, 2, 256, ["@8192", *change.split()])
    for i in range(16):
        params = [f"{p}={rng.random()}" for p in (268176179, 355809299, 432862497, 77372, 1072382024)]
        params += [f"1250789729={i%4/3}", f"168384735={i//4/3}", f"719403620={i%3/2}"]
        yield (noise[:48000], 44100, 1+i%2, 512, params)
    # Exercise the transport independently of the zero-sample parameter flush.
    for events in ["@512 play", "@0 play @4096 355809299=.75 @4352 stop @4608 play",
                   "@0 play 268176179=.4 355809299=.5",
                   "@0 play @8192 1652125811=1 @9216 1652125811=0",
                   "@0 play @4096 1652125811=1 @5120 168384735=1 @6144 355809299=.75 @8192 1652125811=0"]:
        yield (noise[:64000], 48000, 2, 256, events.split())
    long_noise = array("f", (rng.gauss(0, .35) for _ in range(960000)))
    for quality in range(4):
        yield (long_noise, 44100, 2, 512,
                         ["@0", "play", f"168384735={quality / 3}"])
    ids = (268176179, 355809299, 432862497, 1250789729, 77372,
           1072382024, 719403620, 168384735, 2559, 1652125811)
    for param in ids:
        events = ["@0", "play"]
        for i in range(1, 60):
            events.extend([f"@{i * 1024}", f"{param}={rng.random()}"])
        yield (noise[:131072], 48000, 2, 128, events)
    for rate in (44100, 48000, 96000, 192000):
        events = ["@0", "play"]
        for i in range(1, 80):
            events.append(f"@{i * 1024}")
            events.extend(f"{p}={rng.random()}" for p in rng.sample(ids, 3))
            if i % 7 in (0, 2):
                events.append("stop" if i % 7 == 0 else "play")
        yield (noise, rate, 2, 128, events)
    for events in ["@0 play @4096 1652125811=1 @5120 168384735=1 @6144 168384735=.3333 @8192 1652125811=0",
                   "@0 play @1024 268176179=.991790787 432862497=.853071386 @4096 432862497=.06671058581"]:
        yield (noise[:28000], 48000, 2, 128, events.split())


def main(probe, plugin):
    expected = Path(__file__).with_name("renders.sha256").read_text().splitlines()
    total = 0
    with tempfile.TemporaryDirectory() as directory:
        for index, (digest, case) in enumerate(zip(expected, cases(), strict=True), 1):
            total += check(probe, plugin, Path(directory), index, digest, *case)
        # Exercise the right channel alone, then verify bypass clears the meter.
        source = Path(directory) / "tone.raw"
        tone = array("f", (x for i in range(25600) for x in (0, .75 * math.sin(math.pi*i/4))))
        source.write_bytes(tone.tobytes())
        for bypass in (0, 1):
            cmd = [probe, plugin, source, Path(directory) / "out.raw", 48000, 2, 256, 32, 1,
                   "@24576", f"1652125811={bypass}"]
            log = subprocess.check_output(list(map(str, cmd)), text=True)
            db = float(log.split("reduction ")[1].split()[0])
            if abs(db - (0 if bypass else 10.235)) > .01:
                raise AssertionError(f"Unexpected gain reduction {db} dB with bypass={bypass}")
    print(f"{len(expected)} cases passed, {total:,} float samples verified")


if __name__ == "__main__":
    main(*sys.argv[1:])
