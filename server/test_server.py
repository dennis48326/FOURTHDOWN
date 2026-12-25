#!/usr/bin/env python3
"""Tests a fourthdown-server from outside, with a client of its own (Python's hashlib, not live_proto.c).

    python test_server.py <path of the fourthdown-server program>

Starts the program on 127.0.0.1 with an empty data folder and stops it again. About a minute. Needs Python 3.8, nothing else.
"""
import hashlib, hmac, os, random, shutil, socket, struct, subprocess, sys, tempfile, time

MAGIC, MEET = 0x3156444C, 0x4D56444C
HELLO, COOKIE, LOGIN, REFUSED, WELCOME, ACK, BYE = range(1, 8)
(SESSION, SESSION_END, SEARCH, PRESENCE, FRIEND, INVITE, TELL, MATCH, STATS_PUT, STATS_GET) = range(32, 42)
(SESSION_IS, FOUND, FOUND_END, FRIEND_IS, TOLD, MATCH_KEY, STATS_ARE, KICK) = range(64, 72)
OTHER_VERSION, NAME_TAKEN, BAD_NAME, NO_ACCOUNT, CLOSED, FULL, BANNED, ELSEWHERE, LOST, LATER = range(3, 13)
HEAD = struct.Struct('<IIIIIB')
PORT = 32177


def mac(key, *parts):
    return hmac.new(key, b''.join(parts), hashlib.sha256).digest()


class Player:
    def __init__(self, name, secret=None, play=(1, 2, 3), port=PORT):
        self.name, self.secret, self.play = name, secret or os.urandom(32), play
        self.to = ('127.0.0.1', port)
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.bind(('127.0.0.1', 0))
        self.s.setblocking(False)
        self.id = self.xuid = self.count = self.seq = self.got = 0
        self.acked = 0
        self.waiting = {}
        self.inbox = []
        self.why = None

    def raw(self, seconds=1.0):
        end = time.time() + seconds
        while True:
            try:
                return self.s.recv(4096)
            except (BlockingIOError, ConnectionResetError):
                if time.time() >= end:
                    return None
                time.sleep(0.002)

    def plain(self, kind, body):
        self.s.sendto(HEAD.pack(MAGIC, 0, 0, 0, 0, kind) + body, self.to)

    def ask(self, kind, body, wanted):
        for _ in range(6):
            self.plain(kind, body)
            end = time.time() + 0.5
            while time.time() < end:
                p = self.raw(0.1)
                if p and p[20] in wanted:
                    return p[20], p[21:], p
        return None, None, None

    def login(self, version=1):
        nonce = os.urandom(16)
        kind, b, _ = self.ask(HELLO, struct.pack('<I16s44x', version, nonce), (COOKIE, REFUSED))
        if kind == REFUSED:
            self.why = b[16]
            return False
        if kind is None:
            self.why = -1
            return False
        cookie, server = b[:16], b[16:32]
        verifier = mac(self.secret, server)
        proof = mac(verifier, b'P', nonce, cookie)
        key = mac(verifier, b'K', nonce, cookie)
        for new in (0, 1):
            body = struct.pack('<I16s16s16s3I32sB32s', version, nonce, cookie, self.name.encode(), *self.play, proof, new, verifier if new else b'')
            kind, b, p = self.ask(LOGIN, body, (REFUSED, WELCOME))
            if kind == WELCOME:
                assert hmac.compare_digest(mac(key, b'\1', p[:-8])[:8], p[-8:]), 'the welcome is not genuine'
                assert b[:16] == nonce
                self.key = key
                self.id, self.xuid, self.online = struct.unpack_from('<IQH', b, 16)
                self.why = None
                return True
            self.why = b[16] if b else -1
            if self.why != NO_ACCOUNT:
                return False
        return False

    def send(self, kind, seq, body=b'', key=None):
        self.count += 1
        p = HEAD.pack(MAGIC, self.id, self.count, seq, self.got, kind) + body
        self.s.sendto(p + mac(key or self.key, b'\0', p)[:8], self.to)

    def say(self, kind, body=b''):
        self.seq += 1
        self.waiting[self.seq] = (kind, body)
        self.send(kind, self.seq, body)

    def poll(self):
        owe = False
        while True:
            try:
                p = self.s.recv(4096)
            except (BlockingIOError, ConnectionResetError):
                break
            if len(p) < 29 or not hmac.compare_digest(mac(self.key, b'\1', p[:-8])[:8], p[-8:]):
                self.inbox.append((-1, p))
                continue
            _, _, _, seq, ack, kind = HEAD.unpack_from(p)
            for s in [s for s in self.waiting if s <= ack]:
                del self.waiting[s]
            if seq:
                owe = True
                if seq == self.got + 1:
                    self.got = seq
                    self.inbox.append((kind, p[21:-8]))
            elif kind == BYE:
                self.inbox.append((BYE, b''))
        if owe:
            self.send(ACK, 0)

    def wait(self, kind, seconds=2.0):
        """The next message of this kind; the others stay."""
        end = again = time.time()
        end += seconds
        while True:
            self.poll()
            for i, (k, b) in enumerate(self.inbox):
                if k == kind:
                    del self.inbox[i]
                    return b
            if time.time() > end:
                return None
            if time.time() - again > 0.3:
                again = time.time()
                for s, (k, b) in sorted(self.waiting.items()):
                    self.send(k, s, b)
            time.sleep(0.003)

    def alive(self):
        """Still signed in? A question that always has an answer."""
        r = random.randrange(1 << 32)
        self.say(STATS_GET, struct.pack('<IQ', r, self.xuid))
        while True:
            b = self.wait(STATS_ARE, 1.5)
            if b is None or struct.unpack_from('<I', b)[0] == r:
                return b is not None

    def bye(self):
        self.send(BYE, 0)

    # what the game does
    def open_match(self, attrs, places=(1, 1, 0, 0), id=0):
        self.say(SESSION, struct.pack('<Q4BB', id, *places, len(attrs)) + b''.join(struct.pack('<IH', k, len(v)) + v for k, v in attrs))
        b = self.wait(SESSION_IS)
        return b and struct.unpack('<Q16s', b)

    def search(self, filters=(), session=0, most=25):
        self.say(SEARCH, struct.pack('<IQBB', 7, session, most, len(filters)) + b''.join(struct.pack('<Iq', *f) for f in filters))
        if self.wait(FOUND_END, 3) is None:
            return None
        found = []
        while (b := self.wait(FOUND, 0)) is not None:
            found.append(b)
        return found

    def friends(self):
        """What the server has said about others, newest last: {name: (gone, state, session)}"""
        out = {}
        time.sleep(0.1)
        while (b := self.wait(FRIEND_IS, 0.15)) is not None:
            xuid, name, gone, state, session = struct.unpack_from('<Q16sBIQ', b)
            out[name.rstrip(b'\0').decode()] = (gone, state, session)
        return out


failed = 0


def check(what, ok, more=''):
    global failed
    failed += not ok
    print(('ok      ' if ok else 'FAILED  ') + what + (' (%s)' % (more,) if more != '' and not ok else ''), flush=True)


def start(program, data, *options, port=PORT):
    p = subprocess.Popen([program, '--bind', '127.0.0.1', '--port', str(port), '--data', data, *options], stdout=open(os.path.join(data, 'log.txt'), 'a'))
    time.sleep(0.4)
    return p


def stop(p):
    p.terminate()
    p.wait(10)


def main():
    program = os.path.abspath(sys.argv[1])
    data = tempfile.mkdtemp(prefix='fourthdown-test-')
    server = start(program, data)
    try:
        run(program, data, server)
        check('the server is still running', server.poll() is None)
    finally:
        if server.poll() is None:
            stop(server)
    limits(program)
    shutil.rmtree(data, ignore_errors=True)
    print('%d failed' % failed if failed else 'everything passed')
    return failed != 0


def run(program, data, server):
    ann, ben = Player('Ann'), Player('Ben')
    check('a new player signs in (SHA-256, HMAC as in Python)', ann.login(), ann.why)
    check('a second one', ben.login() and ben.online == 2, ben.why)

    thief = Player('aNN')
    check('a taken name with another key is refused', not thief.login() and thief.why == NAME_TAKEN, thief.why)
    old = Player('Old')
    check('another version is told so', not old.login(version=99) and old.why == OTHER_VERSION, old.why)
    bad = Player('Bad\tname')
    check('a name that cannot be shown is refused', not bad.login() and bad.why == BAD_NAME, bad.why)

    # matches
    opened = ann.open_match([(1, struct.pack('<q', 0)), (3, struct.pack('<q', 2)), (5, 'Ann'.encode('utf-16le')), (6, bytes(100))])
    check('a match is opened', opened is not None and opened[0] != 0)
    found = ben.search()
    check('the other player finds it, with all of it', found and len(found) == 1 and struct.unpack_from('<IQI', found[0])[1:] == (opened[0], ann.id) and 'Ann'.encode('utf-16le') in found[0])
    check('she does not find her own', ann.search() == [])
    check('a filter that fits', len(ben.search([(3, 2)])) == 1)
    check('a filter that does not', ben.search([(3, 1)]) == [])
    other = Player('Other', play=(1, 2, 4))
    other.login()
    check('a player with another game does not see it', other.search() == [])
    ann.open_match([], places=(1, 0, 0, 0), id=opened[0])
    check('nobody finds a full one', ben.search() == [])
    check('but by its number', len(ben.search(session=opened[0])) == 1)
    ann.open_match([], id=opened[0])
    for i in range(12):
        ann.open_match([(100 + i, bytes(200))], id=opened[0]) if i < 1 else ann.say(SESSION, struct.pack('<Q4BB', opened[0], 1, 1, 0, 0, 1) + struct.pack('<IH', 100 + i, 200) + bytes(200))
    time.sleep(0.2)
    found = ben.search()
    check('a match does not grow until it signs others out', ben.alive() and found is not None and len(found) == 1)

    # challenges and the match itself
    ben.say(TELL, struct.pack('<I', ann.id) + b'play?')
    check('a challenge arrives', ann.wait(TOLD) == struct.pack('<I', ben.id) + b'play?')
    other.say(TELL, struct.pack('<I', ann.id) + b'no')
    check('not from a player with another game', ann.wait(TOLD, 0.4) is None)
    ben.say(MATCH, struct.pack('<I', ann.id))
    ben.say(MATCH, struct.pack('<I', ann.id))
    k1, k2 = ben.wait(MATCH_KEY), ben.wait(MATCH_KEY)
    ann.say(MATCH, struct.pack('<I', ben.id))
    k3 = ann.wait(MATCH_KEY)
    check('both get the same key for a match', k1 and k1 == k2 and k3 and k3[4:] == k1[4:])
    key = k1[4:]
    a, b, c = (socket.socket(socket.AF_INET, socket.SOCK_DGRAM) for _ in range(3))
    for s in (a, b, c):
        s.bind(('127.0.0.1', 0))
        s.settimeout(0.6)

    def meet(s, side, key=key):
        s.sendto(struct.pack('<I16sBB', MEET, key, side, 1) + socket.inet_aton('192.168.7.7') + struct.pack('>H', 7000 + side) + bytes(12), ben.to)
        try:
            return s.recv(200)
        except socket.timeout:
            return None
    m = meet(b, 0)
    check('the first match socket waits', m and m[21] == 0)
    m = meet(a, 1)
    check('the second is told where the first is, at home too', m and m[21] == 2 and struct.unpack_from('>H', m, 26)[0] == b.getsockname()[1] and m[28:32] == socket.inet_aton('192.168.7.7'))
    check('a wrong key gets no answer', meet(c, 0, os.urandom(16)) is None)
    packet = struct.pack('<I', 0x4B354E46) + os.urandom(200)
    a.sendto(packet, ben.to)
    try:
        check('the server passes packets of the match on', b.recv(500) == packet)
    except socket.timeout:
        check('the server passes packets of the match on', False)
    c.sendto(packet, ben.to)
    try:
        b.recv(500)
        check('but not a stranger\'s', False)
    except socket.timeout:
        check('but not a stranger\'s', True)

    # friends
    ann.friends(), ben.friends()
    ann.say(FRIEND, struct.pack('<BQ', 0, ben.xuid))
    check('a friend request arrives', ben.friends().get('Ann', (1, 0, 0))[:2] == (0, 0x80000000))
    ben.say(FRIEND, struct.pack('<BQ', 2, ann.xuid))
    check('accepted: friends, online', ann.friends().get('Ben', (1, 0, 0))[1] & 1 == 1 and ben.friends().get('Ann', (1, 0, 0))[1] & 1 == 1)
    ann.say(INVITE, struct.pack('<BQQ', 0, ben.xuid, opened[0]))
    f = ben.friends().get('Ann', (1, 0, 0))
    check('an invitation arrives, with the match', f[1] & 0x08000000 and f[2] == opened[0], f)
    ben.say(INVITE, struct.pack('<BQQ', 2, ann.xuid, opened[0]))
    f = ann.friends().get('Ben', (1, 0, 0))
    check('and the answer', f[1] & 0x10000000, f)
    ann.say(STATS_PUT, struct.pack('<IHBQ', 1, 2, 1, 5))
    ben.say(STATS_GET, struct.pack('<IQ', 77, ann.xuid) + struct.pack('<IHBQ', 1, 2, 0, 0) + struct.pack('<IHBQ', 1, 3, 0, 0))
    check('records are kept', ben.wait(STATS_ARE) == struct.pack('<IIHBQIHBQ', 77, 1, 2, 1, 5, 1, 3, 0, 0))

    # somebody who means harm
    check('a packet with a wrong seal does nothing', (other.send(BYE, 0, key=os.urandom(32)), other.alive())[1])
    ann.poll()
    nasty = Player('Nasty', play=(1, 2, 3))
    nasty.login()
    for i in range(190):                    # as much as he may at once; she does not even confirm meanwhile
        nasty.seq += 1
        nasty.send(TELL, nasty.seq, struct.pack('<I', ann.id) + bytes(900))
    time.sleep(0.5)
    check('nobody can sign another out by writing a lot', ann.alive())
    for i in range(400):
        nasty.seq += 1
        nasty.send(TELL, nasty.seq, struct.pack('<I', ann.id))
    time.sleep(0.3)
    check('he is signed out himself', not nasty.alive())

    r = random.Random(5)
    t = time.time()
    junk = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    kinds = [HELLO, COOKIE, LOGIN, REFUSED, WELCOME, ACK, BYE] + list(range(32, 42)) + list(range(64, 72)) + [255]
    n = 0
    while time.time() - t < 8:
        body = r.randbytes(r.choice([0, 1, 3, 20, 64, 150, 600, 1200, 1900]))
        junk.sendto(r.choice([body, struct.pack('<I', MEET) + body, struct.pack('<I', 0x4B354E46) + body, HEAD.pack(MAGIC, r.choice([ann.id, ben.id, 0, 5]), r.getrandbits(32), 1, 9, r.choice(kinds)) + body]), ben.to)
        n += 1
    check('%d packets of rubbish: the players do not notice' % n, server.poll() is None and ann.alive() and ben.alive())
    ok = True
    for i in range(400):                    # the same, sealed: from a player who is signed in
        size = r.choice([0, 1, 7, 8, 13, 14, 20, 31, 60, 300, 1152])
        body = bytearray(r.randbytes(size))
        if r.random() < 0.5 and size >= 14:
            body[:8] = struct.pack('<Q', r.choice([ann.xuid, ben.xuid, other.xuid, 0]))
        other.say(r.choice(kinds[7:]), bytes(body))
        time.sleep(0.035)
        other.poll()
    check('400 malformed messages from a signed-in player', server.poll() is None and other.alive() and ann.alive())

    # many
    t = time.time()
    names = [Player('Many%d' % i) for i in range(5)]
    signed = [p.login() for p in names]
    check('five new names an hour from one address, then no more', signed.count(True) >= 1 and signed.count(False) >= 1 and names[-1].why == LATER, (signed, names[-1].why))
    ann2 = Player('Ann', secret=ann.secret)
    check('the same player from another PC', ann2.login() and ann2.xuid == ann.xuid, ann2.why)
    check('the first one is told', ann.wait(KICK) == bytes([ELSEWHERE]))
    with open(os.path.join(data, 'banned.txt'), 'w') as f:
        f.write('BEN\n')
    check('a banned player is told and out', ben.wait(KICK, 3) == bytes([BANNED]))
    ben2 = Player('Ben', secret=ben.secret)
    check('and does not come back', not ben2.login() and ben2.why == BANNED, ben2.why)
    os.remove(os.path.join(data, 'banned.txt'))
    time.sleep(6)                           # (it writes every 5 s)

    # the data after a restart: a second server on a copy
    copy = tempfile.mkdtemp(prefix='fourthdown-test-')
    shutil.copy(os.path.join(data, 'accounts.txt'), copy)
    second = start(program, copy, '--closed', port=PORT + 1)
    try:
        ann3 = Player('Ann', secret=ann.secret, port=PORT + 1)
        check('after a restart the player is known', ann3.login() and ann3.xuid == ann.xuid, ann3.why)
        check('and her friends', ann3.friends().get('Ben', (1, 0, 0))[0] == 0)
        ann3.say(STATS_GET, struct.pack('<IQ', 78, ann.xuid) + struct.pack('<IHBQ', 1, 2, 0, 0))
        check('and her records', ann3.wait(STATS_ARE) == struct.pack('<IIHBQ', 78, 1, 2, 1, 5))
        new = Player('Newcomer', port=PORT + 1)
        check('--closed takes no new names', not new.login() and new.why == CLOSED, new.why)
    finally:
        stop(second)
        shutil.rmtree(copy, ignore_errors=True)
    broken = tempfile.mkdtemp(prefix='fourthdown-test-')
    whole = open(os.path.join(data, 'accounts.txt'), 'rb').read()
    open(os.path.join(broken, 'accounts.txt'), 'wb').write(whole[:len(whole) // 2])
    third = start(program, broken, port=PORT + 2)
    time.sleep(0.5)
    check('a damaged file is not written over', third.poll() == 1 and os.path.getsize(os.path.join(broken, 'accounts.txt')) == len(whole) // 2)
    if third.poll() is None:
        stop(third)
    shutil.rmtree(broken, ignore_errors=True)


def limits(program):
    """A full house of friends: accounts made by hand, 150 players, 45 of them here, one with 100 friends."""
    data = tempfile.mkdtemp(prefix='fourthdown-test-')
    sid = os.urandom(16)
    secrets = [os.urandom(32) for _ in range(150)]
    base = 0x0009000000000000
    with open(os.path.join(data, 'accounts.txt'), 'w', newline='\n') as f:
        f.write('fourthdown-server 1\nid %s\nnext 200\n' % sid.hex())
        for i, s in enumerate(secrets):
            f.write('player %d %s 20000 P%d\n' % (base + 1 + i, mac(s, sid).hex(), i))
        for i in range(1, 101):
            f.write('friend %d %d\nfriend %d %d\n' % (base + 1, base + 1 + i, base + 1 + i, base + 1))
        f.write('end\n')
    server = start(program, data)
    try:
        players = [Player('P%d' % i, secret=s) for i, s in enumerate(secrets)]
        done = 0
        for p in players[1:46]:                 # (one address may only ask so often: that takes most of the time)
            while not p.login():
                if p.why != -1:
                    break
            done += p.xuid != 0
            p.poll()
        check('45 players sign in', done == 45, done)
        check('the one with 100 friends too', players[0].login() and players[0].online >= 2, players[0].why)
        f = {}
        for _ in range(12):
            f.update(players[0].friends())
            if len(f) == 100:
                break
        check('and sees them all', len(f) == 100, len(f))
        for p in players[1:46]:
            p.poll()
        for p in players[1:46]:
            p.open_match([(1, struct.pack('<q', 1))])
        n = players[0].search()
        check('25 of 45 matches, no more', n is not None and len(n) == 25, n is not None and len(n))
        check('nobody was lost', all(p.alive() for p in players[:20]))
    finally:
        stop(server)
        shutil.rmtree(data, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
