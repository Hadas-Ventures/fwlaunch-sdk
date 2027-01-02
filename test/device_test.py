"""Runs the example blind against a small MQTT broker and file server.

Everything on the wire is real: TLS with client certificates, ECDSA signatures,
pw_rpc packets and log tokens. Run by test.sh.
"""

import argparse
import hashlib
import http.server
import os
import pathlib
import queue
import re
import signal
import socket
import ssl
import struct
import subprocess
import sys
import threading
import time

parser = argparse.ArgumentParser()
parser.add_argument('--device', required=True, type=pathlib.Path)
parser.add_argument('--tokens', required=True)
parser.add_argument('--work', required=True, type=pathlib.Path)
args = parser.parse_args()
sys.path.insert(0, str(args.work))  # Python code generated from the .proto files.

from device.v1 import device_pb2 as pb  # noqa: E402
from dusk_pb2 import GlareGuardAdjusted, MoveFinished, SetPositionRequest  # noqa: E402
from pw_rpc.internal import packet_pb2  # noqa: E402
from pw_tokenizer import detokenize  # noqa: E402
from pw_tokenizer.tokens import pw_tokenizer_65599_hash as token_hash  # noqa: E402

DEVICE_ID = 'device-1'
work = args.work
state = work / 'state'


def openssl(*command, data=None):
    return subprocess.run(['openssl', *command], input=data, check=True, cwd=work,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE).stdout


def make_keys():
    for name in ('ca', 'other_ca', 'server', 'other', 'device', 'platform', 'brand'):
        openssl('ecparam', '-name', 'prime256v1', '-genkey', '-noout', '-out', f'{name}.key')
        openssl('ec', '-in', f'{name}.key', '-pubout', '-out', f'{name}.pub')
    for name in ('ca', 'other_ca'):
        openssl('req', '-x509', '-key', f'{name}.key', '-subj', f'/CN={name}', '-days', '2',
                '-out', f'{name}.pem')
    for name, common_name, ca in (('server', 'gateway', 'ca'), ('other', 'gateway', 'other_ca'),
                                  ('device', DEVICE_ID, 'ca')):
        openssl('req', '-new', '-key', f'{name}.key', '-subj', f'/CN={common_name}',
                '-out', f'{name}.csr')
        (work / 'san').write_text('subjectAltName=IP:127.0.0.1\n')
        openssl('x509', '-req', '-in', f'{name}.csr', '-CA', f'{ca}.pem', '-CAkey', f'{ca}.key',
                '-CAcreateserial', '-days', '2', '-extfile', 'san', '-out', f'{name}.pem')


def sign(key, message):
    """ECDSA P-256 as r then s, 32 bytes each."""
    der = openssl('dgst', '-sha256', '-sign', f'{key}.key', data=message)
    out, at = b'', 2
    for _ in range(2):
        size = der[at + 1]
        out += int.from_bytes(der[at + 2:at + 2 + size], 'big').to_bytes(32, 'big')
        at += 2 + size
    return out


class Broker:
    """Just enough MQTT 3.1.1 for one device."""

    def __init__(self, certificate='server'):
        self.context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.context.load_cert_chain(work / f'{certificate}.pem', work / f'{certificate}.key')
        self.context.load_verify_locations(work / 'ca.pem')
        self.context.verify_mode = ssl.CERT_REQUIRED
        self.listener = socket.create_server(('127.0.0.1', 0))
        self.port = self.listener.getsockname()[1]
        self.messages = queue.Queue()
        self.connection = None
        self.connects = 0
        self.tls_failures = 0
        self.subscribed = threading.Event()
        self.on_update_check = None
        self.hello = None
        self.lock = threading.Lock()
        threading.Thread(target=self.accept, daemon=True).start()

    def accept(self):
        while True:
            raw, _ = self.listener.accept()
            try:
                self.serve(self.context.wrap_socket(raw, server_side=True))
            except ssl.SSLError:
                self.tls_failures += 1
            except (OSError, EOFError):
                pass
            self.subscribed.clear()

    @staticmethod
    def read(connection, size):
        data = b''
        while len(data) < size:
            part = connection.recv(size - len(data))
            if not part:
                raise EOFError
            data += part
        return data

    def serve(self, connection):
        subject = dict(item[0] for item in connection.getpeercert()['subject'])
        assert subject['commonName'] == DEVICE_ID
        while True:
            kind = self.read(connection, 1)[0]
            size = shift = 0
            while True:
                byte = self.read(connection, 1)[0]
                size |= (byte & 127) << shift
                shift += 7
                if byte < 128:
                    break
            body = self.read(connection, size)
            if kind == 0x10:  # CONNECT
                assert body[:7] == b'\x00\x04MQTT\x04' and body[7] == 2, body
                assert body[12:] == DEVICE_ID.encode()
                self.connects += 1
                self.send(connection, b'\x20\x02\x00\x00')
            elif kind == 0x82:  # SUBSCRIBE
                assert body[4:] == f'd/{DEVICE_ID}/down'.encode() + b'\x01'
                self.connection = connection
                self.send(connection, b'\x90\x03' + body[:2] + b'\x01')
                self.subscribed.set()
            elif kind & 0xF0 == 0x30:  # PUBLISH, always QoS 1
                assert kind & 6 == 2
                topic_size = struct.unpack('>H', body[:2])[0]
                assert body[2:2 + topic_size] == f'd/{DEVICE_ID}/up'.encode()
                message = pb.DeviceMessage.FromString(body[4 + topic_size:])
                self.send(connection, b'\x40\x02' + body[2 + topic_size:4 + topic_size])
                self.messages.put(message)
                if message.HasField('update_check'):
                    if self.on_update_check:
                        self.publish(self.on_update_check())
                    self.publish(pb.PlatformMessage(caught_up=pb.CaughtUp()))
            elif kind == 0xC0:  # PINGREQ
                self.send(connection, b'\xd0\x00')

    def send(self, connection, data):
        with self.lock:
            connection.sendall(data)

    def publish(self, message):
        topic = f'd/{DEVICE_ID}/down'.encode()
        body = struct.pack('>H', len(topic)) + topic + b'\x00\x07' + message.SerializeToString()
        size, prefix = len(body), b''
        while True:
            prefix += bytes([size % 128 | (128 if size > 127 else 0)])
            size //= 128
            if not size:
                break
        self.send(self.connection, b'\x32' + prefix + body)

    def expect(self, field, check=lambda body: True, seconds=15):
        """The next message of this kind that passes. Others are skipped."""
        deadline = time.monotonic() + seconds
        seen = []
        while time.monotonic() < deadline:
            try:
                message = self.messages.get(timeout=0.2)
            except queue.Empty:
                continue
            body = getattr(message, message.WhichOneof('body'))
            if message.WhichOneof('body') == field and check(body):
                return body
            if message.HasField('hello'):
                self.hello = body
            seen.append(str(message).replace('\n', ' ')[:150])
        raise AssertionError(f'No {field} in {seconds} s. Saw: ' + '\n'.join(seen))


class Files(http.server.BaseHTTPRequestHandler):
    """Serves firmware with range requests, slowly enough to interrupt."""
    files = {}
    requests = []
    delay = 0.0

    def do_GET(self):
        data = Files.files[self.path]
        start = int(re.fullmatch(r'bytes=(\d+)-\d+', self.headers['Range'])[1])
        Files.requests.append(start)
        self.send_response(206)
        self.send_header('Content-Range', f'bytes {start}-{len(data) - 1}/{len(data)}')
        self.send_header('Content-Length', str(len(data) - start))
        self.end_headers()
        try:
            for at in range(start, len(data), 16384):
                self.wfile.write(data[at:at + 16384])
                time.sleep(Files.delay)
        except OSError:
            pass

    def log_message(self, *_):
        pass


def image(version, extra='', size=300_000):
    head = f'FWLAUNCH-IMAGE 1\nversion={version}\n{extra}\n'.encode()
    return head + os.urandom(size - len(head))


def offer(release, version, data, files_port):
    Files.files[f'/{release}'] = data
    major, minor, patch = map(int, version.split('.'))
    digest = hashlib.sha256(data)
    statement = f'fwlaunch-firmware-v1\nprod_1\nesp32c6\n{version}\n{digest.hexdigest()}\n'
    manifest = pb.Manifest(
        release_id=release, product_id='prod_1', hardware='esp32c6', revisions=['B'],
        version=version, version_number=major * 1000000 + minor * 1000 + patch, size=len(data),
        sha256=digest.digest(), url=f'http://127.0.0.1:{files_port}/{release}',
        expires_at_ms=int(time.time() * 1000) + 600_000,
        brand_signature=sign('brand', statement.encode())).SerializeToString()
    return pb.PlatformMessage(update=pb.SignedManifest(
        manifest=manifest, signature=sign('platform', manifest)))


class Device:
    running = []

    def __init__(self, port, **options):
        extra = [part for name, value in options.items()
                 for part in (f'--{name.replace("_", "-")}', str(value))]
        self.process = subprocess.Popen(
            [args.device, '--host', '127.0.0.1', '--port', str(port), '--ca', work / 'ca.pem',
             '--cert', work / 'device.pem', '--key', work / 'device.key',
             '--device-id', DEVICE_ID, '--product-id', 'prod_1',
             '--platform-key', work / 'platform.pub', '--brand-key', work / 'brand.pub',
             '--state', state, '--firmware-version', '2.1.0', '--hardware', 'esp32c6',
             '--revision', 'B', '--trial-ms', '500', '--retry-max', '500', *extra],
            stdin=subprocess.PIPE, text=True)
        Device.running.append(self)

    def type(self, line):
        self.process.stdin.write(line + '\n')
        self.process.stdin.flush()

    def cut_power(self):
        self.process.send_signal(signal.SIGKILL)
        self.process.wait()


def command(name, percent, seconds=30):
    packet = packet_pb2.RpcPacket(
        type=packet_pb2.REQUEST, channel_id=1, call_id=1,
        service_id=token_hash('fernway.dusk.Dusk'), method_id=token_hash(name),
        payload=SetPositionRequest(percent_closed=percent).SerializeToString())
    return pb.PlatformMessage(command=pb.Command(
        id=os.urandom(8).hex(), expires_at_ms=int((time.time() + seconds) * 1000),
        rpc_packet=packet.SerializeToString()))


def step(text):
    print(f'- {text}', flush=True)


def main():
    make_keys()
    tokens = detokenize.Detokenizer(args.tokens)
    files = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Files)
    threading.Thread(target=files.serve_forever, daemon=True).start()
    files_port = files.server_address[1]

    step('refuses a server with a certificate from someone else')
    impostor = Broker('other')
    device = Device(impostor.port)
    time.sleep(2)
    assert impostor.tls_failures > 0 and impostor.connects == 0
    device.cut_power()

    step('connects and says what it is')
    broker = Broker()
    device = Device(broker.port)
    hello = broker.expect('hello')
    assert (hello.firmware_version, hello.hardware, hello.revision) == ('2.1.0', 'esp32c6', 'B')
    assert hello.previous_version == ''
    broker.expect('health', lambda health: health.free_memory_bytes > 0)

    step('applies flags and refuses one out of range')
    broker.publish(pb.PlatformMessage(config=pb.Config(version=3, flags=[
        pb.FlagValue(number=1, value=70, assignment_id=2**63 + 5),
        pb.FlagValue(number=2, value=1)])))
    applied = broker.expect('config_applied')
    assert applied.version == 3 and list(applied.rejected) == [2]

    step('runs a command once, answers, and sends an event and an exposure')
    broker.publish(pb.PlatformMessage(log_upload=pb.LogUpload(
        until_ms=int(time.time() * 1000) + 60_000)))
    request = command('SetPosition', 40)
    broker.publish(request)
    broker.publish(request)
    result = broker.expect('command_result')
    assert result.id == request.command.id and not result.expired
    answer = packet_pb2.RpcPacket.FromString(result.rpc_packet)
    assert (answer.type, answer.status, answer.channel_id) == (packet_pb2.RESPONSE, 0, 1)
    exposure = broker.expect('exposures').exposures[0]
    assert exposure.assignment_id == 2**63 + 5
    assert abs(exposure.time_ms / 1000 - time.time()) < 10
    event = broker.expect('events').events[0]
    assert event.id == token_hash('fernway.dusk.MoveFinished')
    assert MoveFinished.FromString(event.payload).duration_ms == 40 * 2000 // 70

    step('uploads logs as tokens that the database turns into text')
    is_move = 'Moved to 40% at speed 70'
    entry = broker.expect('logs').entries[0]
    text = str(tokens.detokenize(entry.tokenized))
    assert is_move in text and entry.level == 2, text
    assert entry.module == token_hash('DUSK') & 0xFFFF
    assert str(tokens.database.domains['pw_log_module_names'][entry.module][0]) == 'DUSK'

    step('applies negative, decimal and choice flags')
    broker.publish(pb.PlatformMessage(config=pb.Config(version=4, flags=[
        pb.FlagValue(number=1, value=70, assignment_id=2**63 + 5),
        pb.FlagValue(number=3, value=-4),
        pb.FlagValue(number=4, decimal_value=0.5),
        pb.FlagValue(number=5, value=2)])))
    applied = broker.expect('config_applied')
    assert applied.version == 4 and not applied.rejected
    broker.publish(command('SetGlareGuard', 1))
    broker.expect('command_result')
    device.type('light 60000')  # Half of it counts, which is below the limit of 40000.
    device.type('light 60000')  # Now 45000. Closes fully, less the offset of 4.
    batch = broker.expect('events')
    assert batch.events[0].id == token_hash('fernway.dusk.GlareGuardAdjusted')
    assert GlareGuardAdjusted.FromString(batch.events[0].payload).lux == 45_000
    moved = broker.expect('events').events[0] if len(batch.events) == 1 else batch.events[1]
    assert MoveFinished.FromString(moved.payload).duration_ms == (96 - 40) * 2000 // 70
    broker.publish(pb.PlatformMessage(config=pb.Config(version=5, flags=[
        pb.FlagValue(number=1, value=70, assignment_id=2**63 + 5),
        pb.FlagValue(number=3, value=-11),
        pb.FlagValue(number=4, decimal_value=float('nan')),
        pb.FlagValue(number=5, value=3)])))
    assert list(broker.expect('config_applied').rejected) == [3, 4, 5]
    broker.publish(pb.PlatformMessage(config=pb.Config(version=6, flags=[
        pb.FlagValue(number=1, value=70, assignment_id=2**63 + 5)])))
    broker.expect('config_applied')
    broker.publish(command('SetPosition', 40))
    broker.expect('command_result')
    broker.expect('events')

    step('refuses commands that are out of range, unknown or too late')
    broker.publish(command('SetPosition', 101))
    broker.publish(command('Explode', 0))
    broker.publish(command('SetPosition', 10, seconds=-1))
    statuses = [packet_pb2.RpcPacket.FromString(broker.expect('command_result').rpc_packet).status
                for _ in range(2)]
    assert statuses == [3, 5], statuses  # INVALID_ARGUMENT, NOT_FOUND
    late = broker.expect('command_result')
    assert late.expired and not late.rpc_packet

    step('continues a download after losing power, then installs')
    update = offer('rel_1', '2.2.0', image('2.2.0', size=2_000_000), files_port)
    broker.on_update_check = lambda: update
    Files.delay = 0.02
    broker.publish(update)
    broker.expect('update_status', lambda s: s.state == pb.UPDATE_STATE_DOWNLOADING)
    time.sleep(1)
    device.cut_power()
    Files.delay = 0
    device = Device(broker.port)
    broker.expect('update_status', lambda s: s.state == pb.UPDATE_STATE_INSTALLED)
    assert len(Files.requests) == 2 and Files.requests[1] > 100_000, Files.requests
    broker.expect('update_status', lambda s: s.state == pb.UPDATE_STATE_CONFIRMED)
    broker.on_update_check = None

    step('kept its flags')
    broker.publish(command('SetPosition', 0))
    broker.expect('events', lambda batch: MoveFinished.FromString(
        batch.events[0].payload).duration_ms == 0)

    step('returns from firmware that fails its self-test')
    bad = offer('rel_2', '2.3.0', image('2.3.0', 'self_test=fail\n'), files_port)
    broker.on_update_check = lambda: bad
    broker.publish(bad)
    status = broker.expect('update_status', lambda s: s.release_id == 'rel_2' and s.failure)
    assert (status.state, status.failure) == (pb.UPDATE_STATE_ROLLED_BACK,
                                              pb.UPDATE_FAILURE_SELF_TEST)

    step('returns from firmware that crashes at the start, and reports the crash')
    crashing = offer('rel_3', '2.3.1', image('2.3.1', 'crash_after_ms=100\n'), files_port)
    broker.on_update_check = lambda: crashing
    broker.publish(crashing)
    status = broker.expect('update_status', lambda s: s.release_id == 'rel_3' and s.failure)
    assert status.state == pb.UPDATE_STATE_ROLLED_BACK
    broker.on_update_check = None
    crash = broker.expect('crash')
    assert crash.firmware_version == '2.3.1'

    step('reports a crash with its reason, logs and addresses')
    device.type('crash')
    crash = broker.expect('crash')
    reason = [str(entry) for entry in tokens.database.token_to_entries[crash.reason]]
    assert 'Crashed on purpose at %u%%' in reason[0], reason
    assert 'About to crash' in str(tokens.detokenize(crash.logs[-2].tokenized))
    lines = subprocess.run(
        ['addr2line', '-fCe', args.device, *(hex(frame - 1) for frame in crash.frames)],
        check=True, stdout=subprocess.PIPE, text=True).stdout
    assert 'fernway::' in lines and 'main.cc' in lines, lines

    step('switches back to the firmware it still has')
    hello = broker.hello
    # The failed trial used the spare slot, so there is nothing to go back to.
    assert (hello.firmware_version, hello.previous_version) == ('2.2.0', '')
    good = offer('rel_4', '2.4.0', image('2.4.0'), files_port)
    broker.on_update_check = lambda: good
    broker.publish(good)
    broker.expect('update_status', lambda s: s.state == pb.UPDATE_STATE_CONFIRMED)
    broker.on_update_check = None
    broker.publish(pb.PlatformMessage(switch_back=pb.SwitchBack(
        release_id='rel_4', to_version='2.2.0')))
    hello = broker.expect('hello', lambda h: h.firmware_version == '2.2.0')
    assert hello.previous_version == '2.4.0'
    broker.expect('update_status', lambda s: s.state == pb.UPDATE_STATE_ROLLED_BACK)

    step('refuses firmware the brand did not sign')
    fake = offer('rel_5', '2.5.0', image('2.5.0'), files_port)
    manifest = pb.Manifest.FromString(fake.update.manifest)
    manifest.brand_signature = sign('platform', b'anything')
    raw = manifest.SerializeToString()
    broker.publish(pb.PlatformMessage(update=pb.SignedManifest(
        manifest=raw, signature=sign('platform', raw))))
    status = broker.expect('update_status', lambda s: s.release_id == 'rel_5')
    assert status.failure == pb.UPDATE_FAILURE_BRAND_SIGNATURE

    step('checks in now and then, and sends what waited')
    device.cut_power()
    device = Device(broker.port, check_in=3000)
    broker.expect('hello', lambda h: h.check_in_seconds == 3)

    def connected(wanted, seconds=10):
        deadline = time.monotonic() + seconds
        while broker.subscribed.is_set() != wanted:
            assert time.monotonic() < deadline, f'Not {"" if wanted else "dis"}connected'
            time.sleep(0.02)

    connected(False)
    before = broker.connects
    device.type('move 30')
    broker.expect('events')
    assert broker.connects == before + 1
    connected(False)
    device.type('stay')  # As when someone plugs it in.
    broker.expect('hello', lambda h: h.check_in_seconds == 0)
    time.sleep(4)
    assert broker.subscribed.is_set() and broker.connects == before + 2

    step('stops when told to')
    device.process.terminate()
    assert device.process.wait(timeout=5) == 128 + signal.SIGTERM
    print('All device checks passed')


try:
    main()
finally:
    for started in Device.running:
        started.process.kill()
