#!/usr/bin/env python3
"""Drive the soundapp hwtest console (test firmware 1.2.0+) without resetting the board on open.
usage: hwt_console.py <port> <logfile> <cmd>[@wait_s] ...   (cmd '-' = just wait)
Opens the port O_NONBLOCK + clear DTR/RTS via TIOCMBIC before configuring.
Detects: board reset (boot banner / 'rst:' line) and port loss (CH340 dropped off USB -> device node gone / read error).
"""
import os, sys, time, termios, fcntl, struct, select, datetime

port, logf, cmds = sys.argv[1], sys.argv[2], sys.argv[3:]
TIOCMBIC, TIOCM_DTR, TIOCM_RTS = 0x8004746B, 0x002, 0x004
log = open(logf, "a", buffering=1)
t0 = time.monotonic()

def emit(s):
    line = f"[{datetime.datetime.now().strftime('%H:%M:%S.%f')[:-3]} +{time.monotonic()-t0:7.3f}] {s}"
    log.write(line + "\n"); print(line, flush=True)

def openp():
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    fcntl.ioctl(fd, TIOCMBIC, struct.pack("I", TIOCM_DTR | TIOCM_RTS))
    a = termios.tcgetattr(fd)
    a[0] = 0; a[1] = 0; a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL; a[3] = 0
    a[4] = a[5] = termios.B115200
    a[6][termios.VMIN] = 0; a[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, a)
    fcntl.ioctl(fd, TIOCMBIC, struct.pack("I", TIOCM_DTR | TIOCM_RTS))
    return fd

fd = openp()
buf = b""
events = {"resets": 0, "portloss": 0}

def pump(secs):
    global buf, fd
    end = time.monotonic() + secs
    while time.monotonic() < end:
        try:
            r, _, _ = select.select([fd], [], [], 0.05)
            data = os.read(fd, 4096) if r else b""
            if r and not data:
                raise OSError("EOF")
        except OSError as e:
            events["portloss"] += 1
            emit(f"### PORT LOST ({e}) -- CH340 dropped (USB disconnect)")
            try: os.close(fd)
            except OSError: pass
            while time.monotonic() < end + 15:
                time.sleep(0.2)
                if os.path.exists(port):
                    try:
                        fd = openp(); emit("### port back"); break
                    except OSError:
                        pass
            else:
                emit("### port did not come back"); return
            continue
        buf += data
        while b"\n" in buf:
            l, buf = buf.split(b"\n", 1)
            s = l.decode("utf-8", "replace").rstrip("\r")
            if "rst:" in s or "soundapp hardware test firmware" in s:
                events["resets"] += 1
                emit("### RESET/BOOT seen")
            emit(s)

pump(1.0)
for c in cmds:
    cmd, _, w = c.partition("@")
    w = float(w) if w else 3.0
    if cmd != "-":
        emit(f"### SEND {cmd!r}")
        os.write(fd, (cmd + "\r\n").encode())
    pump(w)
emit(f"### SUMMARY resets={events['resets']} portloss={events['portloss']}")
