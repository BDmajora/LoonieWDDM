#!/usr/bin/env python3
# PROJECT:     LiberNT WDDM tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Tests the emulated GPU through QEMU's qtest interface, without a guest
# COPYRIGHT:   Copyright 2026 LiberNT

import os, re, shutil, signal, socket, struct, subprocess, sys, tempfile, unittest, unittest.mock, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
REG, VRAM, RAM = 0xE0000000, 0xC0000000, 0x00400000
R = {}
for line in open(os.path.join(HERE, '..', 'testgpu.h')):
    m = re.match(r'#define TESTGPU_(\w+)\s+(0x[0-9A-Fa-f]+|\d+)(?:ull)?\s*$', line)
    if m:
        R[m.group(1)] = int(m.group(2), 0)

def head(h, reg): return R['HEAD_BASE'] + h * R['HEAD_STRIDE'] + R['HEAD_' + reg]
def plane(h, p, reg): return R['HEAD_BASE'] + h * R['HEAD_STRIDE'] + R['PLANE_BASE'] + p * R['PLANE_STRIDE'] + R['PLANE_' + reg]
def engine(e, reg): return R['ENGINE_BASE'] + e * R['ENGINE_STRIDE'] + R['ENGINE_' + reg]
def command(op, length=0, value=0, target=0, source=0, rows=0, target_pitch=0, source_pitch=0):
    return struct.pack('<IIIIQQIIII', op, length, value, rows, target, source, target_pitch, source_pitch, 0, 0)

class Machine:
    def __init__(self, binary, driver='vfio-user-pci', machine=()):
        self.dir = tempfile.mkdtemp(prefix='testgpu.')
        path = lambda n: os.path.join(self.dir, n)
        self.trace = path('trace')
        self.gpu = subprocess.Popen([binary, path('gpu'), self.trace])
        listener = socket.socket(socket.AF_UNIX); listener.bind(path('qtest')); listener.listen(1)
        while not os.path.exists(path('gpu')):
            assert self.gpu.poll() is None
        self.qemu = subprocess.Popen(['qemu-system-x86_64', '-machine', 'q35,accel=qtest,memory-backend=ram', '-m', '256',
            '-object', 'memory-backend-memfd,id=ram,size=256M,share=on', '-display', 'none', '-nodefaults', '-serial', 'none', '-qtest-log', 'none',
            '-qtest', 'unix:' + path('qtest'), '-device',
            '{"driver":"%s","bus":"pcie.0","addr":"05.0","socket":{"type":"unix","path":"%s"}}' % (driver, path('gpu')), *machine],
            env=dict(os.environ, LD_PRELOAD=LIBRARY) if driver != 'vfio-user-pci' else None)
        self.link = listener.accept()[0].makefile('rwb', buffering=0)
        listener.close()
        self.config(0x10, REG); self.config(0x18, VRAM | 0xC); self.config(0x1C, 0); self.config(0x04, 0x406)

    def ask(self, *words):
        self.link.write((' '.join(str(w) if isinstance(w, str) else hex(w) for w in words) + '\n').encode())
        answer = self.link.readline().decode().split()
        assert answer and answer[0] == 'OK', (words, answer)
        return int(answer[1], 0) if len(answer) > 1 and len(answer[1]) < 20 else (answer[1] if len(answer) > 1 else None)

    def config(self, reg, value=None):
        self.ask('outl', 0xCF8, 0x80000000 | 5 << 11 | reg)
        return self.ask('inl', 0xCFC) if value is None else self.ask('outl', 0xCFC, value)

    def read(self, reg): return self.ask('readl', REG + reg)
    def write(self, reg, value): self.ask('writel', REG + reg, value)
    def store(self, address, data): self.ask('write', address, len(data), '0x' + data.hex())
    def load(self, address, size):
        self.link.write(b'read 0x%x 0x%x\n' % (address, size))
        return bytes.fromhex(self.link.readline().decode().split()[1][2:])

    def close(self):
        self.link.close(); self.qemu.kill(); self.qemu.wait(); self.gpu.wait()
        shutil.rmtree(self.dir)

class TestGpu(unittest.TestCase):
    def setUp(self):
        signal.alarm(60)
        self.m = Machine(BINARY)

    def tearDown(self):
        self.m.close(); signal.alarm(0)

    def mode(self, h=0, width=64, height=32):
        m = self.m
        for reg, value in (('WIDTH', width), ('HEIGHT', height), ('REFRESH', 60000), ('MODE_COMMIT', 1), ('CONTROL', 7)):
            m.write(head(h, reg), value)

    def flip(self, address, present, immediate=0, h=0, width=64, height=32):
        m = self.m
        for reg, value in (('ENABLE', 1), ('ADDRESS', address), ('PITCH', width * 4), ('SIZE', height << 16 | width),
                           ('PRESENT_LOW', present & 0xFFFFFFFF), ('PRESENT_HIGH', present >> 32)):
            m.write(plane(h, 0, reg), value)
        m.write(head(h, 'FLIP'), immediate)

    def shown(self, h=0): return self.m.read(plane(h, 0, 'SCANNED'))
    def step(self, h=0): self.m.write(head(h, 'STEP'), 1)

    def submit(self, fence, *commands, e=0, base=RAM, root=0, at=None):
        data = b''.join(commands)
        if data: self.m.store(base, data)
        for reg, value in (('ADDRESS_LOW', base if at is None else at), ('ADDRESS_HIGH', 0), ('ROOT_LOW', root & 0xFFFFFFFF),
                           ('ROOT_HIGH', root >> 32), ('LENGTH', len(data)), ('FENCE', fence), ('SUBMIT', 1)):
            self.m.write(engine(e, reg), value)
        self.m.read(engine(e, 'COMPLETED'))

    # One table per level at VRAM 0, 0x1000 and 0x2000, which maps the first 2 MB
    def tables(self, *entries):
        v = R['ADDRESS_VRAM']
        self.m.store(VRAM, struct.pack('<Q', v | 0x1001)); self.m.store(VRAM + 0x1000, struct.pack('<Q', v | 0x2001))
        for page, entry in entries: self.m.store(VRAM + 0x2000 + page * 8, struct.pack('<Q', entry))
        return v | 1

    def fault(self, e=0): return tuple(self.m.read(engine(e, r)) for r in ('STATE', 'FAULT_CAUSE', 'FAULT_LOW'))

    def test_identity(self):
        self.assertEqual(self.m.config(0), R['DEVICE_ID'] << 16 | R['VENDOR_ID'])
        self.assertEqual(self.m.read(R['REG_ID']), R['ID'])
        self.assertEqual(self.m.read(R['REG_VRAM_SIZE']), R['VRAM_SIZE'])
        self.m.write(R['REG_SCRATCH'], 0x12345678)
        self.assertEqual(self.m.read(R['REG_SCRATCH']), 0x12345678)

    def test_poses_as_another_card(self):
        self.m.close()
        with unittest.mock.patch.dict(os.environ, TESTGPU_IDS='10de:1401:1462:3201:a1'):
            self.m = Machine(BINARY)
        self.assertEqual(self.m.config(0x00), 0x140110DE)
        self.assertEqual(self.m.config(0x08), 0x030000A1 | 0x00800000)
        self.assertEqual(self.m.config(0x2C), 0x32011462)
        self.assertEqual(self.m.read(R['REG_ID']), R['ID'])

    def test_wrong_ids_are_refused(self):
        self.assertEqual(subprocess.run([BINARY, 'unused'], env={'TESTGPU_IDS': '10de:1401'}, stderr=subprocess.DEVNULL).returncode, 1)

    def test_vsync_flip_waits_for_vblank(self):
        self.mode(); self.flip(0x1000, 1 << 32 | 5)
        self.assertEqual(self.shown(), 0)
        self.assertEqual(self.m.read(head(0, 'STATUS')) & 2, 2)
        self.step()
        self.assertEqual(self.shown(), 0x1000)
        self.assertEqual((self.m.read(plane(0, 0, 'SCANNED_HIGH')), self.m.read(plane(0, 0, 'SCANNED_LOW'))), (1, 5))
        self.assertEqual(self.m.read(head(0, 'VBLANKS')), 1)

    def test_immediate_flip_shows_at_once(self):
        self.mode(); self.flip(0x2000, 1, immediate=1)
        self.assertEqual((self.shown(), self.m.read(head(0, 'VBLANKS'))), (0x2000, 0))

    def test_second_flip_overtakes_the_first(self):
        self.mode(); self.flip(0x1000, 1); self.flip(0x2000, 2); self.step()
        self.assertEqual((self.shown(), self.m.read(head(0, 'OVERTAKEN')), self.m.read(head(0, 'LATCHED'))), (0x2000, 1, 1))

    def test_mode_set_discards_an_armed_flip(self):
        self.mode(); self.flip(0x1000, 1); self.m.write(head(0, 'MODE_COMMIT'), 1); self.step()
        self.assertEqual((self.shown(), self.m.read(head(0, 'DISCARDED')), self.m.read(head(0, 'LATCHED'))), (0, 1, 0))

    def test_vsync_flips_never_shown_while_immediate_ones_are(self):
        self.mode(); self.m.write(head(0, 'DROP_VSYNC'), R['ALWAYS'])
        for n in range(3):
            self.flip(0x1000 * (n + 1), n + 1); self.step()
        self.assertEqual((self.shown(), self.m.read(head(0, 'LATCHED'))), (0, 0))
        self.flip(0x9000, 9, immediate=1)
        self.assertEqual(self.shown(), 0x9000)

    def test_late_flip(self):
        self.mode(); self.m.write(head(0, 'DELAY'), 2); self.flip(0x1000, 1)
        seen = []
        for _ in range(4):
            self.step(); seen.append(self.shown())
        self.assertEqual(seen, [0, 0, 0x1000, 0x1000])

    def test_lost_vblank_interrupt(self):
        self.mode(); self.m.write(R['REG_IRQ_STATUS'], R['ALWAYS']); self.m.write(head(0, 'LOSE_VBLANKS'), 1)
        self.step(); first = self.m.read(R['REG_IRQ_STATUS'])
        self.step(); second = self.m.read(R['REG_IRQ_STATUS'])
        self.assertEqual((first & 1, second & 1, self.m.read(head(0, 'VBLANKS'))), (0, 1, 2))

    def test_heads_are_independent(self):
        self.mode(0); self.mode(1); self.flip(0x1000, 1, h=0); self.flip(0x3000, 2, h=1); self.step(1)
        self.assertEqual((self.shown(0), self.shown(1)), (0, 0x3000))

    def test_screen_checksum(self):
        pixels = bytes(range(256)) * 32
        self.mode(); self.m.store(VRAM + 0x4000, pixels); self.flip(0x4000, 1, immediate=1)
        self.assertEqual(self.m.read(head(0, 'CRC')), zlib.crc32(pixels))
        self.m.write(head(0, 'CONTROL'), 5)
        self.assertEqual(self.m.read(head(0, 'CRC')), zlib.crc32(bytes(len(pixels))))

    def test_automatic_vblanks(self):
        self.mode(); self.m.write(head(0, 'CONTROL'), 3)
        while self.m.read(head(0, 'VBLANKS')) < 3: pass
        self.assertLess(self.m.read(head(0, 'SCANLINE')), 32 + 2)

    def test_message_interrupt(self):
        m = self.m
        self.assertEqual(m.config(0x50) & 0xFF, 5)
        m.config(0x54, RAM + 0x8000); m.config(0x58, 0); m.config(0x5C, 0x4321); m.config(0x50, 0x00810005)
        m.write(R['REG_IRQ_ENABLE'], 1 << 30); m.write(R['REG_IRQ_RAISE'], 1 << 30)
        while m.ask('readl', RAM + 0x8000) != 0x4321: pass
        self.assertEqual(m.read(R['REG_IRQ_STATUS']), 1 << 30)

    def test_engine_fills_and_copies(self):
        v = R['ADDRESS_VRAM']
        self.submit(7, command(1, 64, 0xA5A5A5A5, v | 0x100), command(2, 64, 0, RAM + 0x9000, v | 0x100))
        self.assertEqual(self.m.read(engine(0, 'COMPLETED')), 7)
        self.assertEqual(self.m.load(RAM + 0x9000, 64), b'\xA5' * 64)
        self.assertEqual(self.m.load(VRAM + 0x100, 64), b'\xA5' * 64)

    def test_engine_copies_a_rectangle(self):
        v = R['ADDRESS_VRAM']
        self.submit(1, command(1, 8, 0x11111111, v, rows=4, target_pitch=32), command(2, 8, 0, RAM + 0x9000, v, 4, 16, 32))
        self.assertEqual(self.m.load(VRAM, 40), (b'\x11' * 8 + bytes(24) + b'\x11' * 8))
        self.assertEqual(self.m.load(RAM + 0x9000, 64), (b'\x11' * 8 + bytes(8)) * 4)

    def test_current_job(self):
        self.submit(5, command(3)); self.submit(6, command(0), base=RAM + 0x1000)
        self.assertEqual(self.m.read(engine(0, 'CURRENT')), 5)
        self.m.write(engine(0, 'OPEN_GATE'), 1)
        self.assertEqual(self.m.read(engine(0, 'CURRENT')), 0)

    def test_gate_holds_and_preemption_drops(self):
        self.submit(1, command(3)); self.submit(2, command(0), base=RAM + 0x1000)
        self.assertEqual((self.m.read(engine(0, 'STATE')), self.m.read(engine(0, 'QUEUED'))), (1, 2))
        self.m.write(engine(0, 'OPEN_GATE'), 1)
        self.assertEqual((self.m.read(engine(0, 'COMPLETED')), self.m.read(engine(0, 'QUEUED'))), (2, 0))
        self.submit(3, command(3)); self.m.write(engine(0, 'PREEMPT'), 77)
        self.assertEqual((self.m.read(engine(0, 'PREEMPTED')), self.m.read(engine(0, 'COMPLETED')), self.m.read(engine(0, 'QUEUED'))), (77, 2, 0))

    def test_hang_ignores_preemption_until_reset(self):
        self.m.write(engine(1, 'HANG'), 1); self.submit(1, command(0), e=1); self.m.write(engine(1, 'PREEMPT'), 5)
        self.assertEqual((self.m.read(engine(1, 'STATE')), self.m.read(engine(1, 'PREEMPTED'))), (2, 0))
        self.m.write(engine(1, 'RESET'), 1); self.submit(2, command(0), e=1)
        self.assertEqual((self.m.read(engine(1, 'STATE')), self.m.read(engine(1, 'COMPLETED'))), (0, 2))

    def test_bad_address_faults(self):
        self.submit(1, command(1, 4, 0, 0x7000000000))
        self.assertEqual((self.m.read(engine(0, 'STATE')), self.m.read(engine(0, 'FAULT_HIGH'))), (3, 0x70))
        self.assertEqual(self.m.read(R['REG_IRQ_STATUS']) >> 24 & 1, 1)

    def test_skipping_a_fault_runs_the_next_buffer(self):
        self.submit(1, command(1, 4, 0, 0x7000000000)); self.submit(2, command(0))
        self.assertEqual(self.m.read(engine(0, 'QUEUED')), 2)
        self.m.write(engine(0, 'SKIP'), 1)
        self.assertEqual((self.m.read(engine(0, 'STATE')), self.m.read(engine(0, 'COMPLETED')), self.m.read(engine(0, 'QUEUED'))), (0, 2, 0))
        self.m.write(engine(0, 'SKIP'), 1)
        self.assertEqual(self.m.read(engine(0, 'COMPLETED')), 2)

    def test_full_queue_refuses(self):
        for fence in range(1, 19): self.submit(fence, command(3))
        self.assertEqual((self.m.read(engine(0, 'QUEUED')), self.m.read(engine(0, 'REFUSED'))), (16, 2))

    def test_virtual_addresses(self):
        v = R['ADDRESS_VRAM']
        root = self.tables((1, RAM | 1), (2, v | 0x9001), (3, RAM + 0x5000 | 1), (4, 2))
        self.submit(1, command(1, 0x1000, 0x77777777, 0x2800), command(2, 0x1000, 0, 0x4000, 0x2000), command(2, 8, 0, 0x2000, 0x4000),
                    root=root, at=0x1000)
        self.assertEqual((self.fault()[0], self.m.read(engine(0, 'COMPLETED'))), (0, 1))
        self.assertEqual(self.m.load(VRAM + 0x9000, 0x1000), bytes(0x800) + b'\x77' * 0x800)
        self.assertEqual(self.m.load(RAM + 0x5000, 0x1000), b'\x77' * 0x800 + bytes(0x800))

    def test_command_across_two_pages(self):
        root = self.tables((1, RAM | 1), (2, RAM + 0x7000 | 1), (3, R['ADDRESS_VRAM'] | 0x9001))
        data = command(1, 8, 0x55555555, 0x3000)
        self.m.store(RAM + 0xFF0, data[:16]); self.m.store(RAM + 0x7000, data[16:])
        self.submit(1, data, base=RAM + 0x9000, root=root, at=0x1FF0)
        self.assertEqual(self.m.load(VRAM + 0x9000, 8), b'\x55' * 8)

    def test_virtual_faults(self):
        root = self.tables((1, RAM | 1), (2, R['ADDRESS_VRAM'] | 0x9005))
        for target, cause in ((0x3008, 'NOT_MAPPED'), (0x40000000, 'NOT_MAPPED'), (0x2010, 'READ_ONLY')):
            self.submit(1, command(1, 4, 1, target), root=root, at=0x1000)
            self.assertEqual(self.fault(), (3, R['FAULT_' + cause], target))
            self.m.write(engine(0, 'SKIP'), 1)
        self.submit(2, root=root, at=0x5000); self.assertEqual(self.m.read(engine(0, 'COMPLETED')), 2)

    def test_translations_stay_until_a_flush(self):
        v = R['ADDRESS_VRAM']
        root = self.tables((1, RAM | 1), (2, v | 0x9001))
        fill = lambda value: command(1, 4, value, 0x2000)
        self.submit(1, fill(1), root=root, at=0x1000); self.tables((2, v | 0xA001))
        self.submit(2, fill(2), root=root, at=0x1000)
        self.assertEqual((self.m.load(VRAM + 0x9000, 4)[0], self.m.load(VRAM + 0xA000, 4)[0]), (2, 0))
        self.submit(3, command(6, source=root), fill(3), root=root, at=0x1000)
        self.assertEqual((self.m.load(VRAM + 0x9000, 4)[0], self.m.load(VRAM + 0xA000, 4)[0]), (2, 3))

    def test_entries_and_physical_commands(self):
        v = R['ADDRESS_VRAM']
        root = self.tables((1, RAM | 1))
        self.submit(1, command(5 | R['CMD_PHYSICAL'], 24, 0, v | 0x2010, v | 0x9001, source_pitch=0x1000), command(1, 0x3000, 9, 0x2000),
                    root=root, at=0x1000)
        self.assertEqual(self.m.load(VRAM + 0x2010, 24), struct.pack('<3Q', v | 0x9001, v | 0xA001, v | 0xB001))
        self.assertEqual(self.m.load(VRAM + 0x9000, 0x3000), struct.pack('<I', 9) * 0xC00)

    def test_stop_record_survives_a_reset(self):
        self.assertEqual(self.m.read(R['REG_STOP_LEFT']), 0xFFFFFFFF)
        self.m.write(head(1, 'CONTROL'), 1); self.m.write(R['REG_STOP_LEFT'], 3); self.m.write(R['REG_RESET'], 1)
        self.assertEqual((self.m.read(R['REG_STOP_LEFT']), self.m.read(R['REG_STOP_HEADS'])), (3, 2))

    def test_reset_and_hotplug(self):
        self.m.write(head(1, 'CONNECTED'), 1)
        self.assertEqual(self.m.read(R['REG_IRQ_STATUS']), 1 << 9)
        self.m.write(R['REG_RESET'], 1)
        self.assertEqual((self.m.read(R['REG_IRQ_STATUS']), self.m.read(head(1, 'CONNECTED'))), (0, 0))

ECAM, REBAR = 0xB0000000, 0x100

@unittest.skipUnless(len(sys.argv) > 2 and sys.argv[2].endswith('.so'), 'needs pciecard.so as the second argument')
class ResizableBar(unittest.TestCase):
    def setUp(self):
        signal.alarm(60)
        with unittest.mock.patch.dict(os.environ, TESTGPU_EXPRESS='1024'):
            self.m = Machine(BINARY, 'testgpu-pcie')
        self.m.ask('outl', 0xCF8, 0x80000064); self.m.ask('outl', 0xCFC, 0)
        self.m.ask('outl', 0xCF8, 0x80000060); self.m.ask('outl', 0xCFC, ECAM | 1)

    def tearDown(self):
        self.m.close(); signal.alarm(0)

    def extended(self, reg, value=None):
        address = ECAM + (5 << 15) + reg
        return self.m.ask('readl', address) if value is None else self.m.ask('writel', address, value)

    def size(self):
        self.m.config(0x18, 0xFFFFFFFF); self.m.config(0x1C, 0xFFFFFFFF)
        return (~(self.m.config(0x1C) << 32 | self.m.config(0x18) & ~0xF) & 0xFFFFFFFFFFFFFFFF) + 1

    def place(self, address):
        self.m.config(0x18, address & 0xFFFFFFFF); self.m.config(0x1C, address >> 32); self.m.config(0x04, 0x406)

    def test_capability(self):
        self.assertEqual(self.extended(REBAR), 0x00010015)
        self.assertEqual(self.extended(REBAR + 4), 0xF << 11)
        self.assertEqual(self.extended(REBAR + 8), 7 << 8 | 1 << 5 | 2)

    def test_every_size(self):
        for index in (7, 8, 9, 10, 8):
            self.m.config(0x04, 0)
            self.extended(REBAR + 8, index << 8)
            self.assertEqual(self.extended(REBAR + 8), index << 8 | 1 << 5 | 2)
            self.assertEqual(self.size(), 1 << index + 20)

    def test_an_unsupported_size_is_ignored(self):
        self.m.config(0x04, 0)
        for index in (6, 11, 31):
            self.extended(REBAR + 8, index << 8)
            self.assertEqual((self.extended(REBAR + 8) >> 8, self.size()), (7, 128 << 20))

    def test_window_reaches_all_of_the_memory(self):
        base = 0x4000000000
        self.place(base)
        self.m.store(base + 0x1000, b'near')
        self.assertNotEqual(self.m.load(base + (512 << 20), 4), b'far!')
        self.m.config(0x04, 0); self.extended(REBAR + 8, 10 << 8); self.place(base)
        self.m.store(base + (1000 << 20), b'far!')
        self.assertEqual((self.m.load(base + 0x1000, 4), self.m.load(base + (1000 << 20), 4)), (b'near', b'far!'))

@unittest.skipUnless(len(sys.argv) > 2 and sys.argv[2].endswith('.so'), 'needs pciecard.so as the second argument')
class Messages(unittest.TestCase):
    def setUp(self):
        signal.alarm(60)
        with unittest.mock.patch.dict(os.environ, TESTGPU_EXPRESS='1024', TESTGPU_MESSAGES='1'):
            self.m = Machine(BINARY, 'testgpu-pcie')

    def tearDown(self):
        self.m.close(); signal.alarm(0)

    def pending(self): return self.m.read(R['MESSAGE_PENDING'])

    def test_each_engine_has_its_message(self):
        self.assertEqual((self.m.read(R['REG_MESSAGES']), self.m.config(0xB0) & 0x7FF00FF), (4, 0x30011))
        self.m.config(0xB0, 0x80000000)
        for message in range(4):
            self.m.write(R['MESSAGE_TABLE'] + message * 16, 0xFEE00000); self.m.write(R['MESSAGE_TABLE'] + message * 16 + 8, 0x40 + message)
            self.m.write(R['MESSAGE_TABLE'] + message * 16 + 12, 0)
        self.assertEqual(self.m.read(R['REG_CONNECTED']), 15)

if __name__ == '__main__':
    BINARY = os.path.abspath(sys.argv.pop(1))
    LIBRARY = os.path.abspath(sys.argv.pop(1)) if len(sys.argv) > 1 and sys.argv[1].endswith('.so') else ''
    unittest.main()
