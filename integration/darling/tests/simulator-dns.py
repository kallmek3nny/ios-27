#!/usr/bin/env python3
"""Exercise the Android DNS adapter on Linux under ASan/UBSan with local addresses."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import socket
import struct
import subprocess
import tempfile

HEADER = struct.Struct('!4I8sI')
CONTEXT = b'ios27dns'


def packet(op, payload=b'', context=CONTEXT):
    return HEADER.pack(1, len(payload), 0, op, context, 0) + payload


def read(sock, size):
    data = bytearray()
    while len(data) < size:
        part = sock.recv(size - len(data))
        assert part, (size, data)
        data.extend(part)
    return bytes(data)


def reply(sock, op, context, host, expected):
    version, size, flags, code, echo, index = HEADER.unpack(read(sock, HEADER.size))
    assert (version, flags, code, echo, index) == (1, 0, op, context, 0)
    body = read(sock, size)
    assert struct.unpack_from('!IIi', body) == (2, 0, 0)
    name, record = body[12:].split(b'\0', 1)
    assert name == host + b'.'
    assert struct.unpack_from('!HHH', record) == (1 if len(expected) == 4 else 28, 1, len(expected))
    assert record[6:-4] == expected


def exercise(path):
    def connect():
        client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        client.settimeout(4)
        client.connect(str(path))
        return client

    def single(number):
        with connect() as client:
            context = struct.pack('!Q', number)
            request = packet(15, struct.pack('!III', 0, 0, 1) + b'127.0.0.1\0', context)
            client.sendall(request[:17])
            client.sendall(request[17:])
            assert read(client, 4) == bytes(4)
            reply(client, 72, context, b'127.0.0.1', socket.inet_aton('127.0.0.1'))

    with ThreadPoolExecutor(max_workers=8) as pool:
        list(pool.map(single, range(32)))
    with connect() as client:
        client.sendall(packet(1))
        assert read(client, 4) == bytes(4)
        for i in range(3):
            context = struct.pack('!Q', 1234 + i)
            query = packet(8, bytes(9) + b'::1\0' + struct.pack('!HH', 28, 1), context)
            receiver, sender = socket.socketpair()
            with receiver, sender:
                receiver.settimeout(4)
                client.sendall(query[:-1])
                socket.send_fds(client, [query[-1:]], [sender.fileno()])
                assert read(receiver, 4) == bytes(4)
            reply(client, 68, context, b'::1', socket.inet_pton(socket.AF_INET6, '::1'))
            client.sendall(packet(63, context=context))
    with connect() as client:
        client.sendall(packet(8, bytes(8) + b'broken'))
        assert struct.unpack('!i', read(client, 4))[0] == -65540
        client.sendall(packet(15, bytes(12) + b'a' * 255 + b'\0'))
        assert struct.unpack('!i', read(client, 4))[0] == -65540
        client.sendall(packet(15, bytes(12) + b'127.0.0.1\0')[:-2])
    single(100)


def main():
    source = Path(__file__).resolve().parents[1] / 'android-simulator-dns.c'
    with tempfile.TemporaryDirectory(prefix='ios27-dns-') as temp:
        binary, path = Path(temp) / 'server', Path(temp) / 'socket'
        subprocess.run(['clang', '-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-pthread',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all', source, '-o', binary],
                       check=True, timeout=45)
        with subprocess.Popen([binary, path], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as server:
            try:
                assert server.stdout.readline().strip() == b'IOS27_DNS_READY'
                exercise(path)
            finally:
                server.stdin.close()
                assert server.wait(timeout=5) == 0
                assert not path.exists()
        print('DNS adapter passed concurrent, shared, fragmented, interrupted and invalid requests')


if __name__ == '__main__':
    main()
