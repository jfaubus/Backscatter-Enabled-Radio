"""Analyse raw_rx captures: python3 rx_an.py <capture.txt> [bpm]
Compares the bytes after the access address with the tag's on-air bytes
(from the host build of ble_adv.c) and reports per-bit errors by position."""
import subprocess, sys, numpy as np
cap = sys.argv[1]; bpm = sys.argv[2] if len(sys.argv) > 2 else '72'
ref_dir = sys.path[0]
n, hexs = subprocess.run([f'{ref_dir}/ref', bpm], capture_output=True, text=True).stdout.split()
pkt = bytes.fromhex(hexs); exp = pkt[5:]          # after preamble + access address
nb = len(exp) * 8
expbits = np.unpackbits(np.frombuffer(exp, np.uint8), bitorder='little')
rows, ts, rssi = [], [], []
for line in open(cap):
    p = line.split()
    if len(p) != 5 or p[0] != 'P': continue
    b = bytes.fromhex(p[4])[:len(exp)]
    rows.append(np.unpackbits(np.frombuffer(b, np.uint8), bitorder='little'))
    ts.append(int(p[2])); rssi.append(int(p[3]))
R = np.array(rows); err = R != expbits
# Other advertisers on the channel also match the access address: drop
# anything whose AdvA (bits 16-63) is off in 8 or more places
foreign = err[:, 16:64].sum(axis=1) >= 8
nf = int(foreign.sum()); R, err = R[~foreign], err[~foreign]
ts = [t for t, f in zip(ts, foreign) if not f]; rssi = [r for r, f in zip(rssi, foreign) if not f]
print(f'{nf} syncs from other devices set aside (AdvA wrong in >= 8 bits)')
ts = np.array(ts); dt = np.diff(ts); dt = dt[(dt > 0)]
med = np.median(dt); missed = int(np.sum(np.maximum(np.round(dt/med) - 1, 0)))
perfect = int(np.sum(~err.any(axis=1)))
print(f'{cap}: {len(R)} access-address matches, median spacing {med/1000:.2f} ms, ~{missed} missed (from gaps) '
      f'-> detection {len(R)/(len(R)+missed)*100:.1f}%')
print(f'packets with all {nb} bits right: {perfect} ({perfect/len(R)*100:.1f}%), RSSI median {np.median(rssi):.0f} dBm')
ber = err.mean(axis=0)
regions = [('PDU header', 0, 16), ('AdvA', 16, 64), ('AdvData', 64, nb-24), ('CRC', nb-24, nb)]
for name, a, b in regions:
    print(f'  {name:10s} bits {a:3d}-{b-1:3d}: bit error rate {ber[a:b].mean()*100:6.3f}%   worst bit {a+int(np.argmax(ber[a:b]))} at {ber[a:b].max()*100:.2f}%')
# errors per packet distribution and first-error position
ne = err.sum(axis=1)
print('  bit errors per packet:', {int(k): int(v) for k, v in zip(*np.unique(np.minimum(ne, 10), return_counts=True))}, '(10 = 10 or more)')
if (ne > 0).any():
    first = np.argmax(err[ne > 0], axis=1)
    print('  first wrong bit (packets with errors): median', int(np.median(first)), ' quartiles', np.percentile(first, [25, 75]).astype(int).tolist())
prof = ' '.join(f'{ber[i:i+16].mean()*100:.2f}' for i in range(0, nb, 16))
print('  BER % per 16-bit block (bit 0 = first PDU bit):', prof)
np.save(cap + '.ber.npy', ber)
