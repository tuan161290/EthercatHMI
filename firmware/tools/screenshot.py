"""Save what the HMI screen shows as a PNG, over the USB console (firmware command 'screenshot').

    python tools/screenshot.py COM3 [out.png] [baud]
    python tools/screenshot.py <saved console output> [out.png]

The second form decodes the last screenshot found in a file, for boards whose console is not a
serial port (Luckfox Lume: 'ehmi-cmd screenshot' writes it into /var/log/ehmi.log).

The baud rate matters only on a board whose console is a UART (Waveshare P4 DEV-KIT: CH343P,
CONFIG_ESP_CONSOLE_UART_BAUDRATE); the USB-Serial-JTAG console of the Guition board ignores it.
A portrait panel shown landscape ("rot 90|270" in the header) is turned back to the HMI's view.

The board keeps running: the port is opened without touching the reset lines. Needs pyserial
(it is in the ESP-IDF Python environment). Format: components/hmi/hmi_screenshot.c.
"""
import base64
import os
import struct
import sys
import time
import zlib

try:
    import serial
except ImportError:  # enough for the saved-output form
    serial = None

TIMEOUT_S = 60


class SavedOutput:
    """Console output saved in a file, read like the serial port; empty reads end capture()."""

    def __init__(self, data):
        self.data = data

    def reset_input_buffer(self):
        pass

    def write(self, _):
        pass

    def read(self, n):
        if not self.data:
            raise EOFError
        part, self.data = self.data[:n], self.data[n:]
        return part


def unpack(data, n_pixels, ps=2):
    """PackBits on little-endian pixels of `ps` bytes (2: rgb565, 3: rgb888, 4: xrgb8888), see
    hmi_screenshot.c."""
    out = bytearray()
    i = 0
    while i < len(data):
        c = data[i]
        i += 1
        if c < 128:
            k = (c + 1) * ps
            out += data[i:i + k]
            i += k
        else:
            out += data[i:i + ps] * (c - 126)
            i += ps
    if len(out) != n_pixels * ps:
        raise ValueError("decoded %d bytes, expected %d" % (len(out), n_pixels * ps))
    return out


def rgb888_to_xrgb8888(raw):
    """B, G, R per pixel (the Waveshare board's 24-bit frame buffer) to B, G, R, X."""
    out = bytearray(len(raw) // 3 * 4)
    out[0::4] = raw[0::3]
    out[1::4] = raw[1::3]
    out[2::4] = raw[2::3]
    return out


def xrgb8888_to_rgb(raw):
    rgb = bytearray(len(raw) // 4 * 3)
    rgb[0::3] = raw[2::4]
    rgb[1::3] = raw[1::4]
    rgb[2::3] = raw[0::4]
    return rgb


def rgb565_to_rgb(raw):
    rgb = bytearray(len(raw) // 2 * 3)
    o = 0
    for (p,) in struct.iter_unpack("<H", raw):
        r, g, b = p >> 11, (p >> 5) & 63, p & 31
        rgb[o] = (r * 527 + 23) >> 6
        rgb[o + 1] = (g * 259 + 33) >> 6
        rgb[o + 2] = (b * 527 + 23) >> 6
        o += 3
    return rgb


def unrotate(raw, w, h, rot):
    """The panel's frame buffer (w x h) back to the HMI's view (h x w). LVGL places the HMI's point
    (x, y) at (y, h - 1 - x) for 90 degrees and at (w - 1 - y, x) for 270 (lv_display_rotate_area)."""
    t = "H" if len(raw) == 2 * w * h else "I"
    src = memoryview(bytes(raw)).cast(t)
    out = bytearray(len(raw))
    dst = memoryview(out).cast(t)
    lw, lh = h, w
    for y in range(lh):
        for x in range(lw):
            px, py = (y, h - 1 - x) if rot == 90 else (w - 1 - y, x)
            dst[y * lw + x] = src[py * w + px]
    return out, lw, lh


def write_png(path, w, h, rgb):
    def chunk(tag, body):
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag + body) & 0xFFFFFFFF)

    stride = w * 3
    rows = b"".join(b"\x00" + bytes(rgb[y * stride:(y + 1) * stride]) for y in range(h))
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def capture(s):
    """One 'screenshot' command. @return (w, h, rot, data, format) or an error text"""
    s.reset_input_buffer()
    s.write(b"screenshot\r\n")
    head = None
    parts = {}
    end = None
    pending = b""
    t0 = time.time()
    while end is None and time.time() - t0 < TIMEOUT_S:
        pending += s.read(65536)
        *lines, pending = pending.split(b"\n")
        for line in lines:
            line = line.strip().decode("ascii", "replace")
            if line.startswith("@SNAP begin"):
                f = line.split()
                head = (int(f[2]), int(f[3]), int(f[6]), int(f[8]) if len(f) > 8 and f[7] == "rot" else 0, f[4])
                parts.clear()
            elif line.startswith("@S ") and head:
                try:
                    _, off, b64 = line.split(" ", 2)
                    parts[int(off, 16)] = base64.b64decode(b64)
                except ValueError:
                    pass  # a log line ran into this one: caught by the checks below
            elif line.startswith("@SNAP end") and head:
                f = line.split()
                end = (int(f[2]), int(f[3], 16))
            elif line.startswith("No frame buffer") or line.startswith("Out of PSRAM"):
                return line
    if head is None or end is None:
        return "no complete screenshot within %d s (is the firmware running, and the port free?)" % TIMEOUT_S
    w, h, size, rot, fmt = head
    data = bytearray()
    for off in sorted(parts):
        if off != len(data):
            return "line at offset 0x%x missing (a log line got in the way)" % len(data)
        data += parts[off]
    if len(data) != size or zlib.adler32(bytes(data)) != end[1]:
        return "checksum mismatch (%d of %d bytes)" % (len(data), size)
    return w, h, rot, data, fmt


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    port = sys.argv[1]
    out = sys.argv[2] if len(sys.argv) > 2 else time.strftime("screenshot_%Y%m%d_%H%M%S.png")

    t0 = time.time()
    if os.path.isfile(port):
        with open(port, "rb") as f:
            try:
                r = capture(SavedOutput(f.read()))
            except EOFError:
                r = "no complete screenshot in %s" % port
        if isinstance(r, str):
            print(r)
            return 1
    else:
        if serial is None:
            print("pyserial is missing")
            return 1
        s = serial.Serial()
        s.port = port
        s.baudrate = int(sys.argv[3]) if len(sys.argv) > 3 else 115200
        s.timeout = 0.2
        s.dtr = False  # no reset
        s.rts = False
        s.open()
        for attempt in range(4):
            r = capture(s)
            if not isinstance(r, str):
                break
            print("attempt %d: %s" % (attempt + 1, r))
        s.close()
    if isinstance(r, str):
        return 1
    w, h, rot, data, fmt = r
    ps = {"xrgb8888": 4, "rgb888": 3}.get(fmt, 2)
    raw = unpack(data, w * h, ps)
    if ps == 3:
        raw, ps = rgb888_to_xrgb8888(raw), 4
    if rot in (90, 270):
        raw, w, h = unrotate(raw, w, h, rot)
    write_png(out, w, h, xrgb8888_to_rgb(raw) if ps == 4 else rgb565_to_rgb(raw))
    print("Saved %s (%dx%d, %d bytes over the port in %.1f s)" % (out, w, h, len(data), time.time() - t0))
    return 0


if __name__ == "__main__":
    sys.exit(main())
