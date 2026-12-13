import serial, time, sys

port = sys.argv[1] if len(sys.argv) > 1 else 'COM7'
baud = int(sys.argv[2]) if len(sys.argv) > 2 else 115200

s = serial.Serial(port, baud, timeout=0.5)
time.sleep(0.8)
s.write(b'\r\n')
buf = b''
t0 = time.time()
while time.time() - t0 < 4:
    b = s.read(200)
    if b:
        buf += b
print("=== BOOT / PROMPT OUTPUT ===")
print(buf.decode(errors='replace'))

for cmd in [b'help\r\n', b'status\r\n', b'ch\r\n', b'pins\r\n']:
    s.write(cmd)
    time.sleep(0.6)
    while s.in_waiting:
        buf += s.read(200)
print("=== AFTER COMMANDS ===")
print(buf.decode(errors='replace'))
s.close()
