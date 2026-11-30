"""Read raw_rx lines from the dongle: python rx_read.py <COM> <seconds> <out.txt>"""
import sys, time, serial
port, secs, out = sys.argv[1], float(sys.argv[2]), sys.argv[3]
s = serial.Serial(port, 115200, timeout=0.5)
s.dtr = True
t_end = time.time() + secs; n = 0
with open(out, 'w') as f:
    while time.time() < t_end:
        line = s.readline().decode(errors='replace').strip()
        if line:
            f.write(line + '\n'); n += line.startswith('P ')
s.close()
print(f'{n} packets in {secs:.0f} s -> {out}')
