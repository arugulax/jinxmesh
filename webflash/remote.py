"""Remote control of a JinxMesh device: see its screen and press its keys.

Speaks the Meshtastic client protocol (the one the phone apps use) over a TCP stream. That is the raw bridge of
the webflash server for a device on the serial cable, or port 4403 of a device on Wi-Fi. The screen comes as
FromRadio.display_frame rectangles (RGB565, little-endian), and keys go in as AdminMessage.send_input_event to
the device itself. Needs a build with MESHTASTIC_MUI_MIRROR. Standard library only.
"""

import random
import socket
import struct
import threading
import time
import zlib

START = b"\x94\xc3"
MAX_PACKET = 512

# AdminMessage fields
ADMIN_SEND_INPUT_EVENT = 27
ADMIN_GET_DISPLAY_FRAME = 50
ADMIN_SET_DISPLAY_MIRROR = 51
PORT_ADMIN = 6

# input broker event codes (firmware src/input/InputBroker.h)
EVENTS = {
    "up": 17, "down": 18, "left": 19, "right": 20,
    "enter": 10, "select": 10, "long-enter": 11, "hold": 11,
    "esc": 27, "back": 27, "cancel": 24,
}
# LVGL key codes that go in as a character
CHARS = {"ctrl": 0x110, "tab": 9, "next": 9, "prev": 11, "backspace": 8, "bs": 8, "del": 127, "home": 2, "end": 3, "space": 32}
ANYKEY = 0xFF


class Problem(Exception):
    pass


# --- protobuf wire format, only what this needs ---------------------------------------------------------------

def varint(n):
    out = bytearray()
    n &= (1 << 64) - 1
    while True:
        b = n & 0x7F
        n >>= 7
        if n:
            out.append(b | 0x80)
        else:
            out.append(b)
            return bytes(out)


def field_varint(number, value):
    return varint(number << 3) + varint(value)


def field_bytes(number, data):
    return varint(number << 3 | 2) + varint(len(data)) + data


def field_fixed32(number, value):
    return varint(number << 3 | 5) + struct.pack("<I", value)


def fields(data):
    """(number, wire type, value) of each field; value is an int or bytes."""
    i, n = 0, len(data)
    while i < n:
        key, i = read_varint(data, i)
        number, kind = key >> 3, key & 7
        if kind == 0:
            value, i = read_varint(data, i)
        elif kind == 2:
            length, i = read_varint(data, i)
            value, i = data[i : i + length], i + length
        elif kind == 5:
            value, i = struct.unpack_from("<I", data, i)[0], i + 4
        elif kind == 1:
            value, i = struct.unpack_from("<Q", data, i)[0], i + 8
        else:
            raise Problem(f"wire type {kind} in a message")
        yield number, kind, value


def read_varint(data, i):
    shift = value = 0
    while True:
        b = data[i]
        i += 1
        value |= (b & 0x7F) << shift
        if b < 0x80:
            return value, i
        shift += 7


def as_dict(data):
    out = {}
    for number, _, value in fields(data):
        out[number] = value
    return out


# --- the connection -------------------------------------------------------------------------------------------

class Remote:
    """One client connection. Call open(), then key()/text()/frame()/mirror(); close() when done."""

    def __init__(self, host, port, on_log=None, to=0, channel=None):
        """to: another node's number, to send keys to it over the mesh through this one (no screen that way).
        Sent with its public key (it needs this node's key among its admin keys), or on channel `channel`, which
        both name "admin" (the older way; it needs admin over the admin channel switched on)."""
        self.host, self.port = host, port
        self.to = to
        self.channel = channel
        self.passkey = b""
        self.answers = []
        self.sent = set()  # ids of the packets sent to the other node
        self.on_log = on_log
        self.sock = None
        self.node = 0
        self.width = self.height = 0
        self.fb = None
        self.frame_id = None
        self.partial = bytearray()
        self.rects = 0
        self.changed = threading.Condition()
        self.listeners = []
        self.config_id = 0
        self.configured = threading.Event()
        self.running = False
        self.text_tail = b""
        self.lock = threading.Lock()
        self.on_packet = None  # called with each MeshPacket as it came, raw bytes
        self.public_key = b""
        self.security = b""  # Config.security as the device sent it

    # transport

    def open(self, timeout=40):
        self.sock = socket.create_connection((self.host, self.port), timeout=10)
        self.sock.settimeout(None)
        self.running = True
        threading.Thread(target=self._reader, daemon=True).start()
        # a serial console that has been printing log text needs to see a frame start before it listens
        self.sock.sendall(START * 16)
        # the device's own info and config only, not the node list (SPECIAL_NONCE_ONLY_CONFIG)
        self.config_id = 69420
        self._send(field_varint(3, self.config_id))
        if not self.configured.wait(timeout):
            self.close()
            raise Problem("the device did not answer the client protocol; is it a JinxMesh build that is running?")
        threading.Thread(target=self._heartbeat, daemon=True).start()
        if self.to:
            self.session()
        return self

    def close(self):
        if not self.sock:
            return
        try:
            if self.running:
                self._send(field_varint(4, 1))  # ToRadio.disconnect
        except OSError:
            pass
        self.running = False
        try:
            self.sock.close()
        except OSError:
            pass
        self.sock = None

    def __enter__(self):
        return self.open()

    def __exit__(self, *exc):
        self.close()

    def _send(self, to_radio):
        if len(to_radio) > MAX_PACKET:
            raise Problem("message too long")
        with self.lock:
            if not self.sock:
                raise OSError("not connected")
            self.sock.sendall(START + struct.pack(">H", len(to_radio)) + to_radio)

    def _heartbeat(self):
        while self.running:
            time.sleep(30)
            try:
                self._send(field_bytes(7, b""))
            except OSError:
                return

    def _reader(self):
        buf = b""
        while self.running:
            try:
                chunk = self.sock.recv(65536)
            except OSError:
                break
            if not chunk:
                break
            buf += chunk
            while True:
                at = buf.find(START)
                if at < 0:
                    self._text(buf[:-1])
                    buf = buf[-1:]
                    break
                if at:
                    self._text(buf[:at])
                    buf = buf[at:]
                if len(buf) < 4:
                    break
                length = buf[2] << 8 | buf[3]
                if length > MAX_PACKET:
                    self._text(buf[:1])
                    buf = buf[1:]
                    continue
                if len(buf) < 4 + length:
                    break
                payload, buf = buf[4 : 4 + length], buf[4 + length :]
                try:
                    self._from_radio(payload)
                except (Problem, IndexError, struct.error):
                    pass
        self.running = False
        with self.changed:
            self.changed.notify_all()

    def _text(self, data):
        if not data or not self.on_log:
            return
        data = self.text_tail + data
        lines = data.split(b"\n")
        self.text_tail = lines.pop()
        for line in lines:
            self.on_log(line.decode(errors="replace").rstrip("\r"))

    # FromRadio

    def _from_radio(self, payload):
        for number, _, value in fields(payload):
            if number == 3:  # my_info
                self.node = as_dict(value).get(1, 0)
            elif number == 13:  # metadata
                display = as_dict(value).get(16)  # DeviceMetadata.display, if present
                if isinstance(display, bytes):
                    d = as_dict(display)
                    self._size(d.get(1, 0), d.get(2, 0))
            elif number == 7:  # config_complete_id
                if value == self.config_id:
                    self.configured.set()
            elif number == 6 and self.on_log:  # log_record
                message = as_dict(value).get(1, b"")
                if isinstance(message, bytes):
                    self.on_log(message.decode(errors="replace"))
            elif number == 2:  # packet
                if self.on_packet:
                    self.on_packet(value)
                self._packet(as_dict(value))
            elif number == 5:  # config
                security = as_dict(value).get(8)
                if isinstance(security, bytes):
                    self.security = security
                    self.public_key = as_dict(security).get(1, b"")
            elif number == 21:  # display_frame
                self._chunk(as_dict(value))

    def _packet(self, p):
        """Answers from the node that keys go to over the mesh: its session key, or why it refuses."""
        if not self.to or not isinstance(p.get(4), bytes):
            return
        data = as_dict(p[4])
        port, payload = data.get(1), data.get(2, b"")
        # an answer from the other node, or this node refusing to send (it answers for the packet it dropped)
        if p.get(1) != self.to and not (port == 5 and data.get(6) in self.sent):
            return
        if port == PORT_ADMIN:
            key = as_dict(payload).get(101)
            if isinstance(key, bytes) and len(key) == 8:
                self.passkey = key
        elif port == 5:  # ROUTING_APP
            reason = as_dict(payload).get(3, 0)
            if reason:
                self.answers.append(reason)
        with self.changed:
            self.changed.notify_all()

    def session(self, timeout=60):
        """Over the mesh: ask the other node for a session key, which every command to it then carries."""
        self.passkey, self.answers = b"", []
        self._admin(field_varint(12, 1), want_response=True)  # get_device_metadata_request
        until = time.monotonic() + timeout
        with self.changed:
            while not self.passkey and not self.answers and time.monotonic() < until and self.running:
                self.changed.wait(1)
        if self.passkey:
            return
        reasons = {1: "no route to it", 3: "no answer from it", 5: "no answer from it", 8: "no answer from it",
                   33: "it does not take commands from this node", 34: "the encryption failed",
                   35: "this node has no key for it yet (it has not been heard)",
                   37: "this node's key is not in its admin keys", 39: "this node has no key for it yet"}
        why = reasons.get(self.answers[0], f"error {self.answers[0]}") if self.answers else "no answer in time"
        raise Problem(f"node !{self.to:08x} refused remote control: {why}")

    def _size(self, width, height):
        if width and height and (width, height) != (self.width, self.height):
            self.width, self.height = width, height
            self.fb = bytearray(width * height * 2)

    def _chunk(self, f):
        self._size(f.get(1, 0), f.get(2, 0))
        if f.get(3, 0) != 2 or self.fb is None:  # RGB565 only
            return
        frame_id, offset, total = f.get(4, 0), f.get(5, 0), f.get(6, 0)
        data = f.get(7, b"")
        if frame_id != self.frame_id or offset != len(self.partial):
            self.frame_id, self.partial = frame_id, bytearray()
            if offset != 0:
                return  # a lost chunk: drop the rest of this frame
        self.partial += data
        if len(self.partial) < total:
            return
        x, y = f.get(8, 0), f.get(9, 0)
        w = f.get(10, 0) or self.width
        h = f.get(11, 0) or self.height
        rect, self.partial, self.frame_id = bytes(self.partial), bytearray(), None
        if len(rect) != w * h * 2 or x + w > self.width or y + h > self.height:
            return
        row = w * 2
        for r in range(h):
            at = ((y + r) * self.width + x) * 2
            self.fb[at : at + row] = rect[r * row : (r + 1) * row]
        with self.changed:
            self.rects += 1
            self.changed.notify_all()
        for listener in list(self.listeners):
            listener(x, y, w, h, rect)

    # AdminMessage to this device

    def _admin(self, admin, want_response=False):
        if self.to and self.passkey:
            admin += field_bytes(101, self.passkey)
        data = field_varint(1, PORT_ADMIN) + field_bytes(2, admin)
        if want_response:
            data += field_varint(3, 1)
        packet_id = random.randint(1, 0xFFFFFFFF)
        packet = field_fixed32(2, self.to or self.node) + field_bytes(4, data) + field_fixed32(6, packet_id)
        if self.to:
            self.sent.add(packet_id)
            packet += field_varint(10, 1)  # want_ack
            if self.channel is None:
                packet += field_varint(17, 1)  # pki_encrypted
            elif self.channel:
                packet += field_varint(3, self.channel)
        self._send(field_bytes(1, packet))

    def input_event(self, code, char=0, x=0, y=0):
        event = field_varint(1, code)
        for number, value in ((2, char), (3, x), (4, y)):
            if value:
                event += field_varint(number, value)
        self._admin(field_bytes(ADMIN_SEND_INPUT_EVENT, event))

    def key(self, name):
        """A named key (see EVENTS and CHARS) or a single character."""
        low = name.lower()
        if low in EVENTS:
            self.input_event(EVENTS[low])
        elif low in CHARS:
            self.input_event(ANYKEY, CHARS[low])
        elif len(name) == 1:
            self.input_event(ANYKEY, ord(name))
        else:
            raise Problem(f"no key named {name!r}; keys: {', '.join(sorted(EVENTS) + sorted(CHARS))}")

    def text(self, s, gap=0.05):
        for ch in s:
            self.input_event(ANYKEY, ord(ch) if ch != "\n" else 13)
            time.sleep(gap)

    def touch(self, x, y, hold=False):
        self.input_event(10 if hold else 28, 0, x, y)  # SELECT with a point is a long press, USER_PRESS a tap

    def mirror(self, on=True):
        self._admin(field_varint(ADMIN_SET_DISPLAY_MIRROR, 1 if on else 0))

    def frame(self, timeout=60, settle=0.6):  # a full picture takes 15 s and more at 115200 baud
        """Ask for a full screen and wait until it has come in and gone quiet; returns the framebuffer or None."""
        with self.changed:
            start = self.rects
        self._admin(field_varint(ADMIN_GET_DISPLAY_FRAME, 1))
        until = time.monotonic() + timeout
        with self.changed:
            while self.rects == start and time.monotonic() < until and self.running:
                self.changed.wait(0.5)
            if self.rects == start:
                return None
            while self.running:
                seen = self.rects
                self.changed.wait(settle)
                if self.rects == seen:
                    break
        return bytes(self.fb)

    def wait_quiet(self, settle=0.6, timeout=10):
        """While mirroring: wait until the screen stops changing."""
        until = time.monotonic() + timeout
        with self.changed:
            while time.monotonic() < until and self.running:
                seen = self.rects
                self.changed.wait(settle)
                if self.rects == seen:
                    return


# --- pictures -------------------------------------------------------------------------------------------------

def rgb565_to_rgb(fb, width, height):
    out = bytearray(width * height * 3)
    for i in range(width * height):
        v = fb[2 * i] | fb[2 * i + 1] << 8
        r, g, b = v >> 11, (v >> 5) & 0x3F, v & 0x1F
        out[3 * i] = (r << 3) | (r >> 2)
        out[3 * i + 1] = (g << 2) | (g >> 4)
        out[3 * i + 2] = (b << 3) | (b >> 2)
    return bytes(out)


def png(fb, width, height, scale=1):
    rgb = rgb565_to_rgb(fb, width, height)
    rows = []
    for y in range(height):
        line = rgb[y * width * 3 : (y + 1) * width * 3]
        if scale > 1:
            line = b"".join(line[x * 3 : x * 3 + 3] * scale for x in range(width))
        rows.extend([b"\x00" + line] * scale)

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    header = struct.pack(">IIBBBBB", width * scale, height * scale, 8, 2, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(b"".join(rows), 6)) + chunk(b"IEND", b"")
