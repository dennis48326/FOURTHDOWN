#!/usr/bin/env python3
"""Tests a fourthdown-server from outside, with a client of its own (Python's hashlib, not live_proto.c).

    python test_server.py <path of the fourthdown-server program>

Starts the program on 127.0.0.1 with an empty data folder and stops it again. About a minute. Needs Python 3.8, nothing else.
"""
import base64, hashlib, hmac, http.server, json, os, random, shutil, socket, struct, subprocess, sys, tempfile, threading, time, urllib.parse

MAGIC, MEET = 0x3156444C, 0x4D56444C
HELLO, COOKIE, LOGIN, REFUSED, WELCOME, ACK, BYE, LINK, LINKED = range(1, 10)
(SESSION, SESSION_END, SEARCH, PRESENCE, FRIEND, INVITE, TELL, MATCH, STATS_PUT, STATS_GET, BOARD_GET, RATE, WIRE, PEER) = range(32, 46)
(SESSION_IS, FOUND, FOUND_END, FRIEND_IS, TOLD, MATCH_KEY, STATS_ARE, KICK, NEWS, BOARD_IS, WIRED, PEERED) = range(64, 76)
OTHER_VERSION, NAME_TAKEN, BAD_NAME, NO_ACCOUNT, CLOSED, FULL, BANNED, ELSEWHERE, LOST, LATER, NEEDS_DISCORD, WAIT, NO_DISCORD, WRONG_ADDRESS, OTHER_GAME = range(3, 18)
LV_OK = 0
HEAD = struct.Struct('<IIIIIB')
PORT, PORT360 = 32177, 32277
TW14 = 0x454109A9
NHL11 = 0x454108FD


def mac(key, *parts):
    return hmac.new(key, b''.join(parts), hashlib.sha256).digest()


class Player:
    def __init__(self, name, secret=None, play=(1, 2, 3), port=PORT, title=0):
        self.title = title                  # 0: a game from before there were several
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
        self.s.sendto(HEAD.pack(MAGIC, self.title if kind == LOGIN else 0, 0, 0, 0, kind) + body, self.to)

    def ask(self, kind, body, wanted):
        for _ in range(6):
            self.plain(kind, body)
            end = time.time() + 0.5
            while time.time() < end:
                p = self.raw(0.1)
                if p and p[20] in wanted:
                    return p[20], p[21:], p
        return None, None, None

    def login(self, version=2):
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
            body = struct.pack('<I16s16s16s3I32sB32s16s', version, nonce, cookie, self.name.encode(), *self.play, proof, new, verifier if new else b'', mac(verifier, b'who')[:16])
            kind, b, p = self.ask(LOGIN, body, (REFUSED, WELCOME))
            if kind == WELCOME:
                assert hmac.compare_digest(mac(key, b'\1', p[:-8])[:8], p[-8:]), 'the welcome is not genuine'
                assert b[:16] == nonce
                self.key = key
                self.id, self.xuid, self.online = struct.unpack_from('<IQH', b, 16)
                self.called = b[54:70].rstrip(b'\0').decode()
                self.why = None
                return True
            self.why = b[16] if b else -1
            if self.why != NO_ACCOUNT:
                return False
        return False

    def link(self, what=1, code=lambda challenge: '', host='play.example.com', said=None, verifier=None, proof=None):
        """what 0: who am I? 1: the code from Discord's page (code(challenge) gets one), 2: forget this PC. (why, name)"""
        nonce, seed = os.urandom(16), os.urandom(32)
        _, b, _ = self.ask(HELLO, struct.pack('<I16s44x', 2, nonce), (COOKIE,))
        cookie, server = b[:16], b[16:32]
        self.app = struct.unpack_from('<Q', b, 32)[0]
        v = mac(self.secret, server)
        c = code(base64.urlsafe_b64encode(hashlib.sha256(mac(seed, v, server, host.encode().ljust(64, b'\0')).hex().encode()).digest()).rstrip(b'=').decode()) if what == 1 else ''
        self.last = struct.pack('<I16s16sB16s32s32s32s64s160s', 2, nonce, cookie, what, mac(v, b'who')[:16], proof or mac(v, b'P', nonce, cookie),
                                (verifier or v) if what == 1 else b'', seed if what == 1 else b'', (said or host).encode(), c.encode())
        end = time.time() + 12
        while time.time() < end:
            _, b, _ = self.ask(LINK, self.last, (LINKED,))
            if b is None:
                return None, ''
            assert b[:16] == nonce
            if b[16] != WAIT:
                return b[16], b[17:33].rstrip(b'\0').decode()
            time.sleep(0.1)
        return WAIT, ''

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
            elif kind == PEERED:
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


class Discord(http.server.BaseHTTPRequestHandler):
    """A stand-in for Discord: a code works once, for the app's secret, and for the PKCE secret it was made for."""
    codes, tokens, asked, slow = {}, {}, [], 0

    def log_message(self, *a):
        pass

    @classmethod
    def code(cls, id, name):
        def make(challenge):
            c = os.urandom(12).hex()
            cls.codes[c] = (challenge, id, name)
            return c
        return make

    def answer(self, status, body):
        b = json.dumps(body).encode()
        self.send_response(status)
        self.send_header('Content-Length', str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def do_POST(self):
        f = dict(urllib.parse.parse_qsl(self.rfile.read(int(self.headers['Content-Length'])).decode()))
        Discord.asked.append((self.path, f, self.headers['User-Agent']))
        time.sleep(Discord.slow)
        if f.get('client_id') != '1234567890123456789' or f.get('client_secret') != 's3cr+t/&=':
            return self.answer(401, {'error': 'invalid_client'})
        if self.path.endswith('/revoke'):
            Discord.tokens.pop(f['token'], None)
            return self.answer(200, {})
        challenge, id, name = Discord.codes.pop(f.get('code'), (None, 0, ''))
        ok = challenge and challenge == base64.urlsafe_b64encode(hashlib.sha256(f.get('code_verifier', '').encode()).digest()).rstrip(b'=').decode()
        if not ok or f.get('redirect_uri') != 'http://127.0.0.1:32101/discord' or f.get('grant_type') != 'authorization_code':
            return self.answer(400, {'error': 'invalid_grant'})
        token = os.urandom(8).hex()
        Discord.tokens[token] = (id, name)
        self.answer(200, {'token_type': 'Bearer', 'access_token': token, 'expires_in': 604800, 'scope': 'identify'})

    def do_GET(self):
        t = Discord.tokens.get(self.headers.get('Authorization', '')[7:])
        if not t:
            return self.answer(401, {'message': '401: Unauthorized'})
        self.answer(200, {'collectibles': {'id': '666', 'username': 'wrong'}, 'id': str(t[0]), 'username': t[1], 'global_name': 'Ann\u00e9 "x" {', 'avatar': None, 'flags': 0})


failed = 0


def check(what, ok, more=''):
    global failed
    failed += not ok
    print(('ok      ' if ok else 'FAILED  ') + what + (' (%s)' % (more,) if more != '' and not ok else ''), flush=True)


def start(program, data, *options, port=PORT):
    p = subprocess.Popen([program, '--bind', '127.0.0.1', '--port', str(port), '--port360', str(port + 100), '--data', data, *options], stdout=open(os.path.join(data, 'log.txt'), 'a'))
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
    news(program)
    boards(program)
    games(program)
    hockey(program)
    limits(program)
    xbox360(program)
    matches(program)
    results(program)
    nhl11(program)
    discord(program)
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


def boards(program):
    """leaderboards and the rating"""
    data = tempfile.mkdtemp(prefix='fourthdown-test-')
    server = start(program, data)
    req = [900]

    def page(p, board=1, start=1, rows=25, ids=(1, 2, 0xFFFE)):
        """(players in it, [(name, values ...)])"""
        req[0] += 1
        p.say(BOARD_GET, struct.pack('<IIIBB', req[0], board, start, rows, len(ids)) + struct.pack('<%dH' % len(ids), *ids))
        out = []
        while True:
            b = p.wait(BOARD_IS)
            if b is None:
                return None
            r, total, n, first, count = struct.unpack_from('<IIBBB', b)
            if r != req[0]:
                continue
            if first != len(out):
                return None
            for i in range(count):
                at = 11 + i * (24 + 9 * len(ids))
                out.append((b[at + 8:at + 24].split(b'\0')[0].decode(),) + tuple(struct.unpack_from('<BQ', b, at + 24 + 9 * k)[1] for k in range(len(ids))))
            if len(out) == n:
                return total, out

    def put(p, board, **v):
        p.say(STATS_PUT, b''.join(struct.pack('<IHBQ', board, int(k[1:]), 2 if k == 'i65534' else 1, x) for k, x in v.items()))

    def rating(p):
        req[0] += 1
        p.say(STATS_GET, struct.pack('<IQ', req[0], p.xuid) + struct.pack('<IHBQ', 1, 0xFFFE, 0, 0) + struct.pack('<IHBQ', 1, 0xFFFF, 0, 0))
        b = p.wait(STATS_ARE)
        return struct.unpack_from('<Q', b, 4 + 7)[0], struct.unpack_from('<Q', b, 4 + 15 + 7)[0]

    def play(a, b, wins, weight=1.0):
        a.say(MATCH, struct.pack('<I', b.id)), a.wait(MATCH_KEY)
        b.say(MATCH, struct.pack('<I', a.id)), b.wait(MATCH_KEY)
        a.say(RATE, struct.pack('<Qdd', b.xuid, wins, weight if wins else 1.0))
        a.alive()
        b.say(RATE, struct.pack('<Qdd', a.xuid, 1 - wins, 1.0 if wins else weight))
        b.alive()
    try:
        cat, dan, eve = Player('Cat'), Player('Dan'), Player('Eve')
        for p in (cat, dan, eve):
            p.login()
        check('a leaderboard nobody is in', page(cat) == (0, []))
        put(cat, 1, i1=1, i2=1), put(dan, 1, i1=1, i3=1), cat.alive(), dan.alive()
        check('with one match they are in it, unrated ones by their wins', page(eve) == (2, [('Cat', 1, 1, 32000), ('Dan', 1, 0, 32000)]), page(eve))
        play(cat, dan, 0)
        check('the winner goes up, the loser as much down', (rating(cat), rating(dan)) == ((31680, 2), (32320, 1)), (rating(cat), rating(dan)))
        cat.say(RATE, struct.pack('<Qdd', dan.xuid, 1.0, 1.0))
        eve.say(RATE, struct.pack('<Qdd', dan.xuid, 1.0, 1.0)), eve.alive()
        check('once a match, and only for a match', rating(cat)[0] == 31680 and rating(eve) == (0, 0))
        put(eve, 1, i65534=99999, i65535=1, i1=1), eve.alive()
        check('nobody sets their own rating', rating(eve)[0] == 32000)
        play(cat, dan, 1, 0.5)
        check('more for beating a better one, less for a short match', 31840 < rating(cat)[0] < 31860 and rating(dan)[0] < 32000, (rating(cat), rating(dan)))
        for bad in (struct.pack('<Qdd', dan.xuid, float('nan'), 1.0), struct.pack('<Qdd', dan.xuid, 1.0, 1e9), b'x', b''):
            cat.say(MATCH, struct.pack('<I', dan.id)), dan.say(MATCH, struct.pack('<I', cat.id)), dan.alive()
            cat.say(RATE, bad)
        check('nonsense changes nothing', 31840 < rating(cat)[0] < 31860)
        put(cat, 2, i1=1, i65534=310), put(dan, 2, i1=1, i65534=402), put(eve, 4, i1=1, i65534=2**64 - 5), put(dan, 4, i1=1, i65534=3)
        for p in (cat, dan, eve):
            p.alive()
        check('the other boards by their points', page(cat, 2, ids=(0xFFFE, 0xFFFF)) == (2, [('Dan', 402, 1), ('Cat', 310, 2)]))
        check('fewer than none come last', [r[0] for r in page(cat, 4)[1]] == ['Dan', 'Eve'])
        for bad in (b'', bytes(14), struct.pack('<IIIBB', 1, 1, 1, 25, 255) + bytes(510), struct.pack('<IIIBB', 1, 1, 1, 25, 9)):
            cat.say(BOARD_GET, bad)
        check('there is no board 0 or 6, and nobody past the end', page(cat, 0) == page(cat, 6) == (0, []) and page(cat, 1, 99) == (3, []), page(cat, 1, 99))
        open(os.path.join(data, 'banned.txt'), 'w').write('Dan\n')
        time.sleep(1.5)
        check('who is banned is not in it', [r[0] for r in page(cat)[1]] == ['Eve', 'Cat'], page(cat))
        time.sleep(5)
        stop(server)
        with open(os.path.join(data, 'accounts.txt'), encoding='ascii') as f:
            text = f.read()
        more = ''.join('player %d %s 20000 P%03d\nstat %d 53450030 1 1 1 3\nstat %d 53450030 1 65534 2 %d\n' % (x, '00' * 32, x % 1000, x, x, 40000 + x % 1000) for x in range(1000000, 1000060))
        with open(os.path.join(data, 'accounts.txt'), 'w', encoding='ascii', newline='\n') as f:
            f.write(text.replace('end\n', more + 'end\n'))
        server = start(program, data)
        cat = Player('Cat', cat.secret)
        cat.login()
        ids = tuple(range(1, 13)) + (0xFFFE,)
        a, b, c = (page(cat, 1, n, 25, ids) for n in (1, 26, 51))
        check('pages of 25, in several packets', [len(x[1]) for x in (a, b, c)] == [25, 25, 12] and a[0] == 62 and a[1][0][0] == 'P059' and b[1][0][0] == 'P034' and c[1][-1][0] == 'Cat')
    finally:
        if server.poll() is None:
            stop(server)
        shutil.rmtree(data, ignore_errors=True)


def games(program):
    """two games on one server, and the data from when there was one"""
    NFL, NHL = 0x53450030, 0x534500FF      # (a number that no built-in game has)
    data = tempfile.mkdtemp(prefix='fourthdown-test-')
    accounts, sid = os.path.join(data, 'accounts.txt'), os.urandom(16)
    secrets = {n: os.urandom(32) for n in ('Ann', 'Ben')}
    with open(accounts, 'w', newline='\n') as f:
        f.write('fourthdown-server 1\nid %s\nnext 200\n' % sid.hex())
        for i, n in enumerate(secrets):
            f.write('player %d %s 20000 %s\n' % (1000 + i, mac(secrets[n], sid).hex(), n))
            f.write('stat %d 1 1 1 %d\nstat %d 1 2 1 %d\n' % (1000 + i, 9, 1000 + i, 4 + i))
        f.write('friend 1000 1001\nfriend 1001 1000\nend\n')
    before = open(accounts, 'rb').read()
    hockey = os.path.join(data, 'games', 'hockey')
    os.makedirs(hockey)

    def write(path, text):
        with open(path, 'w') as f:
            f.write(text)

    def player(name, title):
        p = Player(name, secrets[name], title=title)
        return p if p.login() else None

    def stat(p, board, id):
        p.say(STATS_GET, struct.pack('<IQIHBQ', 5, p.xuid, board, id, 0, 0))
        return struct.unpack('<IIHBQ', p.wait(STATS_ARE))[3:]

    def places(p, board):
        p.say(BOARD_GET, struct.pack('<IIIBBH', 6, board, 1, 25, 1, 0xFFFE))
        b = p.wait(BOARD_IS)
        return [(b[11 + 33 * i + 8:11 + 33 * i + 24].split(b'\0')[0].decode(), struct.unpack_from('<q', b, 11 + 33 * i + 25)[0]) for i in range(b[10])]

    def news_of(p, seconds=0.5):
        b = p.wait(NEWS, seconds)
        return b and b[2:]

    def put(p, board, id, value):
        p.say(STATS_PUT, struct.pack('<IHBQ', board, id, 1, value))

    server = start(program, data)
    try:
        kept = os.path.join(data, 'accounts-before-games.txt')
        check('the older accounts.txt is kept as it was', os.path.exists(kept) and open(kept, 'rb').read() == before)
        ann = player('Ann', 0)
        check('an older game, which does not say which it is, is NFL 2K5 with its records', ann and stat(ann, 1, 2) == (1, 4))
        ben = player('Ben', NFL)
        check('one that says so is the same', ben and stat(ben, 1, 2) == (1, 5) and places(ben, 1) == places(ann, 1) == [('Ben', 32000), ('Ann', 32000)])
        x = Player('Ben', secrets['Ben'], title=NHL)
        check('a game the server does not have is refused', not x.login() and x.why == OTHER_GAME and ben.alive(), x.why)
        ann.bye(), ben.bye()
        time.sleep(6)
    finally:
        stop(server)
    check('the new form of accounts.txt', open(accounts).readline() == 'fourthdown-server 2\n')

    write(os.path.join(hockey, 'game.txt'), 'title 534500FF\nname Hockey\nboard 7 All\nboard 8 Goals\nrating 7 1000\n')
    server = start(program, data)
    check('a game.txt with a mistake: the server does not start', server.wait(5) == 1)
    write(os.path.join(hockey, 'game.txt'), '# a test\ntitle 534500FF\nname Hockey\nboard 7 All\nboard 8 Goals\nthen 7 2\nrating 7 1000 100 400\n')
    server = start(program, data)
    try:
        check('the kept one is not written over', open(kept, 'rb').read() == before)
        ann, ben = player('Ann', NFL), player('Ben', NHL)
        check('with a game.txt of its own another game comes in, under the same name', ann and ben and ben.xuid == 1001 and ann.online == ben.online == 1)
        check('without the records of the first', stat(ben, 1, 2) == (0, 0) and places(ben, 7) == [] and stat(ann, 1, 2) == (1, 4))
        b = None
        while (x := ann.wait(FRIEND_IS, 0.3)) is not None:
            b = x
        check('friends see each other, and which game it is', b and b[8:24].rstrip(b'\0') == b'Ben' and struct.unpack_from('<BIQB', b, 24) == (0, 1, 0, 0) and b[38:].rstrip(b'\0') == struct.pack('<I', NHL) + b'Hockey', b)
        opened = ben.open_match([(1, struct.pack('<q', 0))])
        ben.say(PRESENCE, struct.pack('<IQB32s', 0x13, opened[0], 4, b'abcd'))
        check('not even when it is open', ann.friends().get('Ben', (0, 1, 0)) == (0, 1, 0) and ann.search() == [] and ann.search(session=opened[0]) == [])
        ann.say(TELL, struct.pack('<I', ben.id) + b'play?')
        ann.say(MATCH, struct.pack('<I', ben.id))
        check('nor can they play', ben.wait(TOLD, 0.4) is None and ann.wait(MATCH_KEY, 0.1) is None)
        ben.friends()
        ben.say(INVITE, struct.pack('<BQQ', 0, ann.xuid, opened[0]))
        check('an invitation waits', ann.friends().get('Ben', (0, 1, 0))[1] & 0x08000000 == 0)
        put(ben, 8, 1, 3), put(ben, 1, 2, 77)
        check('records of the same number are apart', stat(ben, 1, 2) == (1, 77) and stat(ann, 1, 2) == (1, 4))

        write(os.path.join(data, 'latestnews.txt'), 'all')
        check('news for all games', news_of(ann, 3) == news_of(ben, 3) == b'all')
        write(os.path.join(hockey, 'latestnews.txt'), 'puck')
        check('news for one', news_of(ben, 3) == b'puck' and news_of(ann) is None)
        os.remove(os.path.join(hockey, 'latestnews.txt'))
        check('gone: those for all again', news_of(ben, 3) == b'all' and news_of(ann) is None)

        old, ann = ann, player('Ann', NHL)
        check('one player, one game at a time', ann and old.wait(KICK) == bytes([ELSEWHERE]))
        check('there the invitation is', ann.friends().get('Ben', (0, 0, 0))[1] & 0x08000000)
        put(ann, 7, 1, 1), put(ben, 7, 1, 1)
        ann.say(MATCH, struct.pack('<I', ben.id)), ann.wait(MATCH_KEY)
        ben.say(MATCH, struct.pack('<I', ann.id)), ben.wait(MATCH_KEY)
        ann.say(RATE, struct.pack('<Qdd', ben.xuid, 1, 1)), ben.say(RATE, struct.pack('<Qdd', ann.xuid, 0, 1))
        time.sleep(0.2)
        r = places(ann, 7)
        check('a rating with the numbers in its game.txt', r == [('Ann', 1050), ('Ben', 950)] and places(ann, 1) == [], r)
        time.sleep(6)
        stop(server)
        server = start(program, data)
        ann, ben = player('Ann', NHL), player('Ben', NFL)
        check('after a restart all of it is there', ann and ben and places(ann, 7) == r and stat(ann, 1, 2) == (0, 0) and stat(ben, 1, 2) == (1, 5) and places(ben, 1) == [('Ben', 32000), ('Ann', 32000)])
        os.remove(os.path.join(hockey, 'game.txt'))
        stop(server)
        server = start(program, data)
        ann = player('Ann', NFL)
        put(ann, 1, 2, 6)
        time.sleep(6)
        check('without its game.txt its records are kept', 'stat 1000 534500ff 7 65534 2 1050\n' in open(accounts).read())
    finally:
        if server.poll() is None:
            stop(server)
        shutil.rmtree(data, ignore_errors=True)


def hockey(program):
    """ESPN NHL 2K5: its three boards"""
    data = tempfile.mkdtemp(prefix='fourthdown-test-')
    server = start(program, data)
    try:
        cat, dan, eve = (Player(n, title=0x53450032) for n in ('Cat', 'Dan', 'Eve'))
        for p in (cat, dan, eve):
            p.login()

        def put(p, *values):
            p.say(STATS_PUT, b''.join(struct.pack('<IHBQ', b, i, 2 if i == 0xFFFE else 1, v) for b, i, v in values)), p.alive()

        def names(board):
            cat.say(BOARD_GET, struct.pack('<IIIBBH', 6, board, 1, 25, 1, 0xFFFE))
            b = cat.wait(BOARD_IS)
            return [b[11 + 33 * i + 8:11 + 33 * i + 24].split(b'\0')[0].decode() for i in range(b[10])]
        put(cat, (2, 0xFFFE, 9), (3, 0xFFFE, 1))
        check('hockey: nobody is in a board without a ranked match', cat.online and names(1) == names(2) == names(3) == [])
        put(cat, (1, 1, 1), (1, 3, 1)), put(dan, (1, 1, 4), (1, 2, 1), (2, 0xFFFE, 12), (3, 0xFFFE, 2)), put(eve, (1, 1, 2), (1, 2, 2), (2, 0xFFFE, 3), (3, 0xFFFE, 6))
        check('hockey: the wins, the goals, the fewest goals against a match', (names(1), names(2), names(3)) == (['Eve', 'Dan', 'Cat'], ['Dan', 'Cat', 'Eve'], ['Dan', 'Cat', 'Eve']), (names(1), names(2), names(3)))
        check('hockey: no fourth board', names(4) == [])
    finally:
        stop(server)
        shutil.rmtree(data, ignore_errors=True)


def news(program):
    """latestnews.txt"""
    data = tempfile.mkdtemp(prefix='fourthdown_')
    path = os.path.join(data, 'latestnews.txt')

    def write(b):
        with open(path, 'wb') as f:
            f.write(b)

    def read(p, seconds=3):
        text, part = b'', 0
        while True:
            b = p.wait(NEWS, seconds)
            if b is None:
                return None
            assert b[0] == part
            text, part = text + b[2:], part + 1
            if part == b[1]:
                return text

    server = start(program, data)
    try:
        ann = Player('Ann')
        check('no latestnews.txt, no news', ann.login() and read(ann, 0.5) is None)
        write('\ufeffWelcome \u201cback\u201d \u2013 it\u2019s on!\r\n\r\nMatches \u2022 8 pm \u00e9\r\n\r\n'.encode())
        want = b'Welcome "back" - it\'s on!\n\nMatches * 8 pm ?'
        r = read(ann)
        check('news for those who are here already', r == want, r)
        ben = Player('Ben')
        r = ben.login() and read(ben)
        check('and at the sign-in', r == want, r)
        write('Notepad\r\nUnicode'.encode('utf-16'))
        r = read(ben)
        check('a file in UTF-16', r == b'Notepad\nUnicode', r)
        write(b'x' * 3000 + b'\n' + b'y' * 100000)
        r = read(ben)
        check('too long: cut', r == b'x' * 2400, r and len(r))
        write(bytes(range(256)) * 3)
        r = read(ben)
        check('rubbish: only what can be shown', r and all(c == 10 or 32 <= c < 127 for c in r), r)
        os.remove(path)
        check('taken away again', read(ben) == b'' and ann.alive() and ben.alive())
    finally:
        stop(server)
        shutil.rmtree(data, ignore_errors=True)


def tdf(*fields):
    """A message as EA's games send it: (name, number or text or list of fields)."""
    def number(v):
        c, v = v & 63, v >> 6
        out = bytearray([c | (128 if v else 0)])
        while v:
            c, v = v & 127, v >> 7
            out.append(c | (128 if v else 0))
        return bytes(out)
    out = b''
    for name, v in fields:
        t = 0
        for c in name.ljust(4):
            t = t << 6 | (ord(c) - 32) & 63
        out += t.to_bytes(3, 'big')
        if isinstance(v, int):
            out += b'\0' + number(v)
        elif isinstance(v, str):
            out += b'\1' + number(len(v) + 1) + v.encode() + b'\0'
        elif isinstance(v, dict):               # texts by name
            out += b'\5\1\1' + number(len(v)) + b''.join(number(len(x) + 1) + x.encode() + b'\0' for kv in v.items() for x in kv)
        elif isinstance(v, tuple) and v and v[0] == 'by number':        # messages: number, fields, number, fields ...
            out += b'\5\0\3' + number(len(v) // 2) + b''.join(number(v[i]) + tdf(*v[i + 1]) + b'\0' for i in range(1, len(v), 2))
        elif isinstance(v, tuple) and v and v[0] == 'class':             # one of a class of its own: the class's number, field
            out += b'\7\1' + number(v[1]) + tdf(v[2]) + b'\0'
        elif isinstance(v, tuple):              # a list, all of one kind; or the kind and number of something ('of', part, kind)
            if v and v[0] == 'of':
                out += b'\x08' + number(v[1]) + number(v[2])
            elif v and isinstance(v[0], int):
                out += b'\4\0' + number(len(v)) + b''.join(map(number, v))
            elif v and isinstance(v[0], str):
                out += b'\4\1' + number(len(v)) + b''.join(number(len(x) + 1) + x.encode() + b'\0' for x in v)
            else:
                out += b'\4\3' + number(len(v)) + b''.join(tdf(*x) + b'\0' for x in v)
        else:
            out += b'\3' + tdf(*v) + b'\0'
    return out


def xbox360(program):
    """The port for games of the Xbox 360, and what one of them asks its maker's server."""
    data = tempfile.mkdtemp(prefix='fourthdown-test-')
    server = start(program, data)
    asked = 0

    def ask(p, wire, part, command, body=b'', pieces=1):
        """The answers to one question: [(part, command, error, kind, number, body)], the news that come with it too."""
        nonlocal asked
        asked += 1
        frame = struct.pack('>HHHHI', len(body), part, command, 0, asked) + body
        n = -(-len(frame) // pieces)
        for i in range(0, len(frame), n):
            p.say(WIRE, bytes([wire, 0]) + frame[i:i + n])
        got, out = b'', []
        end = time.time() + 3
        while time.time() < end:
            b = p.wait(WIRED, 0.3)
            if b is None:
                if out:
                    break
                continue
            assert b[0] == wire
            if b[1] == 2:
                return out + ['closed']
            got += b[2:]
            while len(got) >= 12 and len(got) >= 12 + struct.unpack_from('>H', got)[0]:
                n, pt, c, e, k = struct.unpack_from('>HHHHI', got)
                out.append((pt, c, e, k >> 28, k & 0xFFFFF, got[12:12 + n]))
                got = got[12 + n:]
        return out

    try:
        bob = Player('Bob', port=PORT360, title=TW14)
        check('a game of the Xbox 360 signs in at its own port', bob.login(), bob.why)
        wrong = Player('Bob', secret=bob.secret, title=TW14)
        check('not at the other one', not wrong.login() and wrong.why == OTHER_GAME, wrong.why)
        wrong = Player('Eve', port=PORT360)
        check('and the others not at this one', not wrong.login() and wrong.why == OTHER_GAME, wrong.why)
        eve = Player('Eve')
        eve.login()
        bob.say(FRIEND, struct.pack('<BQ', 0, eve.xuid))
        eve.friends()
        eve.say(FRIEND, struct.pack('<BQ', 2, bob.xuid))
        time.sleep(0.2)
        check('friends across the two ports', eve.friends().get('Bob', (1, 0))[1] & 1 and bob.friends().get('Eve', (1, 0))[1] & 1)

        bob.say(WIRE, bytes([3, 1]) + b'gosredirector.ea.com:42124')
        r = ask(bob, 3, 5, 1, tdf(('NAME', 'tigerwoods-2014-xbl2-ce')))
        check('where is the server of the game', len(r) == 1 and r[0][:4] == (5, 1, 0, 1) and r[0][4] == asked and b'blaze' in r[0][5], r)
        bob.say(WIRE, bytes([3, 2]))
        bob.say(WIRE, bytes([4, 1]) + b'blaze.ea.com:10041')
        r = ask(bob, 4, 9, 7, tdf(('CDAT', [('SVCN', 'tigerwoods-2014-xbl2-ce')])), pieces=9)
        check('its first question, in pieces', len(r) == 1 and r[0][:4] == (9, 7, 0, 1) and b'pingPeriod' in r[0][5], r)
        r = ask(bob, 4, 1, 170, tdf(('GTAG', 'Somebody'), ('XUID', 5)))
        check('it signs in there as who he is here', len(r) == 4 and r[0][3] == 1 and b'Bob\0' in r[0][5] and b'Somebody' not in r[0][5] and [x[1] for x in r[1:]] == [2, 8, 1], r)
        r = ask(bob, 4, 2249, 1)
        check('a long answer comes whole', len(r) == 1 and b'O_TKfilter' in r[0][5], r)
        r = ask(bob, 4, 999, 1)
        check('what it does not know it says', len(r) == 1 and r[0][2:4] == (0x4003, 3), r)
        ask(bob, 4, 9, 11, tdf(('DATA', 'x' * 3000), ('KEY', 'Cache')), pieces=4)
        ask(bob, 4, 9, 11, tdf(('DATA', ''), ('KEY', 'Empty')))
        r = ask(bob, 4, 9, 10, tdf(('KEY', 'Cache')))
        check('it keeps something', len(r) == 1 and b'x' * 3000 in r[0][5], r)
        r = ask(bob, 4, 9, 11, b'\xff\xff\xff\x03' * 200)
        check('rubbish is an error, and the connection goes on', len(r) == 1 and r[0][2:4] == (1, 3) and len(ask(bob, 4, 9, 2)) == 1, r)
        for i in range(40):
            bob.say(WIRE, bytes([i, 1]) + b'x:1')
        eve.say(WIRE, bytes([1, 1]) + b'x:1')
        eve.say(WIRE, bytes([1, 0]) + bytes(12))
        junk = random.Random(7)
        for i in range(60):
            bob.say(WIRE, bytes([i % 10, 0]) + struct.pack('>HHHHI', 200, junk.choice([1, 5, 7, 9, 15, 2249, 30722]), junk.randrange(200), 0, i) + junk.randbytes(200))
        time.sleep(0.5)
        check('rubbish of all kinds', server.poll() is None and bob.alive() and eve.alive())
        time.sleep(5.5)
        stop(server)
        server = start(program, data)
        check('after a restart', bob.login(), bob.why)
        bob = Player('Bob', secret=bob.secret, port=PORT360, title=TW14)
        bob.login()
        bob.say(WIRE, bytes([1, 1]) + b'blaze.ea.com:10041')
        r = ask(bob, 1, 9, 10, tdf(('KEY', 'Cache')))
        check('what it keeps is still there', len(r) == 1 and b'x' * 3000 in r[0][5], r)
    finally:
        if server.poll() is None:
            stop(server)
        shutil.rmtree(data, ignore_errors=True)


def untdf(b):
    """Such a message as a dict: numbers, texts, lists and dicts."""
    at = 0

    def byte():
        nonlocal at
        at += 1
        return b[at - 1]

    def number():
        c = byte()
        v, minus, up = c & 63, c & 64, 6
        while c & 128:
            c = byte()
            v |= (c & 127) << up
            up += 7
        return -v if minus else v

    def text():
        nonlocal at
        n = number()
        at += n
        return b[at - n:at - 1].decode()

    def value(kind):
        nonlocal at
        if kind == 0:
            return number()
        if kind == 1:
            return text()
        if kind == 2:
            n = number()
            at += n
            return b[at - n:at]
        if kind == 3:
            return fields()
        if kind == 4:
            k = byte()
            return [value(k) for _ in range(number())]
        if kind == 5:
            k, v = byte(), byte()
            return {value(k): value(v) for _ in range(number())}
        if kind == 6:
            which = byte()
            return (which, None if which == 127 else field()[1])
        if kind == 7:
            if not byte():
                return None
            r = (number(), field()[1])
            assert byte() == 0
            return r
        if kind == 8:
            return (number(), number())
        if kind == 9:
            return (number(), number(), number())
        raise ValueError('kind %d at %d' % (kind, at))

    def field():
        nonlocal at
        t = int.from_bytes(b[at:at + 3], 'big')
        at += 3
        return ''.join(chr((t >> k & 63) + 32) for k in (18, 12, 6, 0)).strip(), value(byte())

    def fields():
        nonlocal at
        out = {}
        while at < len(b) and b[at]:
            k, v = field()
            out[k] = v
        at += 1
        return out
    return fields()


class Game:
    """A copy of Tiger Woods (or another game of EA's) with its connection to EA's server."""
    def __init__(self, name, secret=None, title=None):
        self.p = Player(name, port=PORT360, title=title or TW14, **({'secret': secret} if secret else {}))
        assert self.p.login(), self.p.why
        self.id, self.got, self.news, self.answers, self.asked = self.p.xuid, b'', [], {}, 0
        self.p.say(WIRE, bytes([1, 1]) + b'blaze.ea.com:10041')
        self.ask(1, 170, ('GTAG', name), ('XUID', 5))

    def read(self, seconds):
        b = self.p.wait(WIRED, seconds)
        if b is None:
            return False
        assert b[1] == 0, 'the server ended the connection'
        self.got += b[2:]
        while len(self.got) >= 12 and len(self.got) >= 12 + struct.unpack_from('>H', self.got)[0]:
            n, part, command, error, k = struct.unpack_from('>HHHHI', self.got)
            body = untdf(self.got[12:12 + n])
            if k >> 28 == 2:
                self.news.append(((part, command), body))
            else:
                self.answers[k & 0xFFFFF] = (error, body)
            self.got = self.got[12 + n:]
        return True

    def ask(self, part, command, *fields):
        """(error, answer)"""
        self.asked += 1
        body = tdf(*fields)
        frame = struct.pack('>HHHHI', len(body), part, command, 0, self.asked) + body
        for i in range(0, len(frame), 900):
            self.p.say(WIRE, bytes([1, 0]) + frame[i:i + 900])
        end = time.time() + 3
        while self.asked not in self.answers and time.time() < end:
            self.read(0.2)
        return self.answers.pop(self.asked, (None, None))

    def told(self, part, command, seconds=2.0, want=lambda b: True):
        """The next news of this kind; those before it are gone."""
        end = time.time() + seconds
        while True:
            while self.news:
                k, b = self.news.pop(0)
                if k == (part, command) and want(b):
                    return b
            if time.time() > end:
                return None
            self.read(0.05)

    def look(self, version='v1', seconds=20, **want):
        rules = tuple([('NAME', k), ('THLD', 'OSDK_matchExact'), ('VALU', v if isinstance(v, tuple) else (v,))] for k, v in sorted(want.items()))
        self.news.clear()
        return self.ask(4, 13, ('CRIT', [('RLST', rules), ('SIZE', [('PCAP', 4)])]), ('DUR', seconds * 1000), ('GSET', 3), ('GVER', version))[1]['MSID']

    def reach(self, game, *others):
        for o in others:
            self.ask(4, 29, ('GID', game), ('TARG', ([('PID', o.id), ('STAT', 2)],)))


def matches(program):
    """Rooms, chat, matches and the search for one, and the packets between those who play."""
    data = tempfile.mkdtemp(prefix='fourthdown-test-')
    server = start(program, data)
    any_ = dict(OSDK_gameMode='abstain', course='abstain')

    def packet(a, b, what, seconds=0.5):
        a.p.send(PEER, 0, struct.pack('<QHH', b.id, 1000, 3074) + what)
        r = b.p.wait(PEERED, seconds)
        return r and (struct.unpack_from('<QHH', r), r[12:])

    try:
        ann, ben, cat = Game('Ann'), Game('Ben'), Game('Cat')

        # rooms and what is said there
        ann.ask(21, 11, ('VWID', 1))
        ann.told(21, 21)
        rooms = [ann.told(21, 31) for _ in range(3)]
        check('EA: the rooms that are always there', [r and r['NAME'] for r in rooms] == ['Clubhouse', 'Practice Green', 'The 19th Hole'], rooms)
        room = rooms[0]['RMID']
        e, r = ann.ask(21, 20, ('RMID', room))
        check('EA: into a room', e == 0 and r['RDAT']['NAME'] == 'Clubhouse' and r['MDAT']['BZID'] == ann.id, r)
        ann.news.clear()
        ben.ask(21, 20, ('RMID', room))
        r = ann.told(21, 50)
        check('EA: who is there is told who comes', r and r['BZID'] == ben.id, r)
        r = ann.told(21, 40)
        check('EA: and the menus how many there are', r and r['POPM'] == {room: 2}, r)
        say = lambda who, text, to, kind: who.ask(15, 1, ('ATTR', {'text': text}), ('TIDS', (to,)), ('TTYP', ('of', kind, 1)))
        cat.news.clear()
        e, r = say(ben, 'hello', room, 21)
        r = ann.told(15, 1)
        check('EA: what is said in a room', e == 0 and r and r['NAME'] == 'Ben' and r['PYLD']['ATTR'] == {'text': 'hello'} and r['SRCE'][2] == ben.id, r)
        check('EA: only there', cat.told(15, 1, 0.3) is None)
        say(cat, 'from outside', room, 21)
        check('EA: and only by those there', ann.told(15, 1, 0.3) is None)
        say(cat, 'psst', ann.id, 0x7802)
        r = ann.told(15, 1)
        check('EA: to one player', r and r['PYLD']['ATTR'] == {'text': 'psst'}, r)
        r = [say(cat, 'x', ann.id, 0x7802)[0] for _ in range(20)]
        check('EA: not without end', r[0] == 0 and r[-1] != 0, r)
        ann.news.clear()
        ben.ask(21, 21, ('RMID', room))
        r = ann.told(21, 51)
        check('EA: and who goes', r and r['MBID'] == ben.id, r)

        # a match that somebody opens
        check('no packets without a match', packet(ann, ben, b'no') is None)
        e, r = ann.ask(4, 1, ('ATTR', {'OSDK_gameMode': '11', 'course': '2'}), ('GSET', 3), ('GVER', 'v1'), ('PCAP', (2, 0)))
        game = r and r.get('GID')
        r = ann.told(4, 20)
        check('EA: a match is opened', e == 0 and r and r['GAME']['GID'] == game and r['GAME']['ATTR']['course'] == '2' and [p['PID'] for p in r['PROS']] == [ann.id], r)
        find = lambda who: who.ask(4, 100, ('GLID', [('RLST', ())]), ('GVER', 'v1'))[1]['NGD']
        check('EA: nobody finds it before the Xbox part is there', find(ben) == 0)
        check('EA: only its host changes it', ben.ask(4, 3, ('GID', game), ('GSTA', 131))[0] != 0)
        ann.ask(4, 15, ('GID', game), ('XSES', 'x'))
        ann.ask(4, 3, ('GID', game), ('GSTA', 130))
        ben.news.clear()
        n = find(ben)
        r = ben.told(4, 201)
        check('EA: then they do', n == 1 and r and r['UPDT'][0]['GAM']['GID'] == game and r['UPDT'][0]['GAM']['HOST'] == ann.id, (n, r))
        ann.news.clear()
        e, r = ben.ask(4, 9, ('GID', game))
        r = ben.told(4, 20)
        check('EA: one joins', e == 0 and r and [p['PID'] for p in r['PROS']] == [ann.id, ben.id], r)
        r = ann.told(4, 21)
        check('EA: the host is told', r and r['PDAT']['PID'] == ben.id, r)
        check('EA: it is full', cat.ask(4, 9, ('GID', game))[0] != 0)
        ann.reach(game, ben)
        check('EA: one side with a connection is not enough', ann.told(4, 30, 0.4) is None)
        ben.reach(game, ann)
        r = ann.told(4, 30)
        check('EA: with both he is in', r and r['PID'] == ben.id and ben.told(4, 30), r)
        r = packet(ann, ben, b'swing')
        check('their packets go to each other', r == ((ann.id, 1000, 3074), b'swing'), r)
        big = os.urandom(1388)
        r = packet(ben, ann, big)
        check('large ones too', r == ((ben.id, 1000, 3074), big))
        check('but nobody else\'s', packet(cat, ann, b'no') is None and packet(ann, cat, b'no') is None)
        ann.news.clear()
        ben.ask(4, 11, ('GID', game), ('PID', ben.id), ('REAS', 6))
        r = ann.told(4, 40)
        check('EA: who leaves is out', r and (r['PID'], r['REAS']) == (ben.id, 6) and packet(ann, ben, b'no') is None, r)
        ben.ask(4, 9, ('GID', game))
        check('in again: they arrive again', packet(ann, ben, b'yes') is not None)
        ben.news.clear()
        ann.p.send(BYE, 0)
        r = ben.told(4, 16, 4)
        check('EA: without its host the match is over', r and r['GID'] == game, r)
        ann = Game('Ann2')

        # the search for one
        mine = ben.look(**any_)
        e, _ = ben.ask(4, 14, ('MSID', mine))
        r = ben.told(4, 10)
        check('EA: a search given up says so', e == 0 and r and (r['MSID'], r['RSLT']) == (mine, 4), r)
        mine = ben.look(seconds=5, **any_)
        t = time.time()
        r = ben.told(4, 10, 8)
        check('EA: nobody there: it ends by itself', r and (r['MSID'], r['RSLT']) == (mine, 3) and 4 < time.time() - t < 7, r)

        def pair(a, b):
            """The one of the two whose game opens the match, the other, and what the match is."""
            end = time.time() + 1.5
            while time.time() < end:
                for x, y in ((a, b), (b, a)):
                    r = x.told(4, 20, 0.05)
                    if r:
                        return x, y, r
            return None, None, None
        ben.look(OSDK_gameMode='abstain', course='4')
        cat.look(OSDK_gameMode='abstain', course='7')
        check('EA: two who want different courses are not put together', pair(ben, cat)[2] is None)
        ben.ask(4, 14)
        cat.ask(4, 14)
        ben.look(OSDK_gameMode='abstain', course='4')
        cat.look(version='v2', **any_)
        check('EA: nor two versions of the game', pair(ben, cat)[2] is None)
        cat.ask(4, 14)
        cat.look(OSDK_gameMode='abstain', course='abstain', tee='abstain')
        host, guest, r = pair(ben, cat)
        check('EA: two who search get a match', r and r['REAS'][1]['RSLT'] == 0, r)
        g = r['GAME']
        check('EA: with what one wants, and for the rest what the game starts with', g['ATTR'].get('course') == '4' and g['ATTR'].get('OSDK_gameMode') == '11' and g['GTYP'] == 'gameType11', g['ATTR'])
        check('EA: the other waits until it can be joined', guest.told(4, 20, 0.4) is None)
        host.ask(4, 15, ('GID', g['GID']), ('XSES', 'x'))
        host.ask(4, 3, ('GID', g['GID']), ('GSTA', 130))
        r = guest.told(4, 20)
        check('EA: then he is in', r and r['GAME']['GID'] == g['GID'] and r['REAS'][1]['RSLT'] == 2 and len(r['PROS']) == 2, r)
        ann.look(version='match_club_protocol')
        r = ann.told(4, 20)
        check('EA: the voice chat beside a match is one of his own', r and len(r['PROS']) == 1, r)
        ann.news.clear()
        ann.ask(10, 1)
        r = ann.told(10, 1, 4)
        r = r and [x['TDF'][1] for x in r['TDFL']]
        check('EA: how many there are; not the voice chats, and nobody plays in a lobby', r and r[0]['LSN'] == 3 and r[0]['MMSN'] == 0 and r[1]['CPCM'] == {0: 3} and (r[0]['AGN'], r[0]['JPN']) == (1, 0), r)
        host.ask(4, 3, ('GID', g['GID']), ('GSTA', 131))
        r = ann.told(10, 1, 8, lambda b: b['TDFL'][0]['TDF'][1]['JPN'] == 2)
        check('EA: two play', r and r['TDFL'][0]['TDF'][1]['AGN'] == 1, r)
        guest.ask(4, 11, ('GID', g['GID']), ('PID', guest.id), ('REAS', 6))
        host.ask(4, 11, ('GID', g['GID']), ('PID', host.id), ('REAS', 6))
        r = ann.told(10, 1, 8, lambda b: b['TDFL'][0]['TDF'][1]['JPN'] == 0)
        check('EA: and no more', r and r['TDFL'][0]['TDF'][1]['AGN'] == 0, r)
        ann.look(**dict(any_, course='30'))
        r = ann.told(10, 1, 8, lambda b: b['TDFL'][0]['TDF'][1]['MMSN'] == 1)
        check('EA: again when it changes', r is not None)
        junk = random.Random(9)
        for i in range(150):
            ann.p.send(PEER, 0, junk.randbytes(junk.choice([0, 3, 11, 12, 13, 700])))
        check('rubbish instead of packets', server.poll() is None and ann.p.alive() and ben.p.alive())
        r = [host.ask(4, 1, ('PCAP', (4, 0)), ('GVER', 'v1'))[0] for _ in range(6)]
        check('EA: not any number of matches', r[0] == 0 and r[-1] != 0, r)
    finally:
        if server.poll() is None:
            stop(server)
        shutil.rmtree(data, ignore_errors=True)


def results(program):
    """What is counted of matches: the players' statistics and the leaderboards."""
    data = tempfile.mkdtemp(prefix='fourthdown-test-')
    server = start(program, data)
    own = lambda who: dict(zip(names, who.ask(7, 5, ('EID', (who.id,)), ('NAME', 'playerstats'))[1]['KSSV']['No_Scope_Defined']['STAT'][0]['STAT']))

    def report(who, number, scores, **his):
        return who.ask(28, 1, ('FNSH', 1), ('PRVT', ('class', 3389482310, ('PRVT', sorted(his.items())))),
                       ('RPRT', [('GAME', ('class', 2086059867, ('GAME', [('PLYR', ('by number', *sum(((p.id, [('SCOR', s)]) for p, s in scores.items()), ())))]))), ('GRID', number), ('GTYP', 'tigerStrokePlay')]))[0]

    def match(host, *others, ranked=True):
        game = host.ask(4, 1, ('ATTR', {'course': '2'}), ('GSET', 0x2F if ranked else 3), ('GVER', 'v1'), ('PCAP', (4, 0)))[1]['GID']
        host.ask(4, 15, ('GID', game), ('XSES', 'x'))
        host.ask(4, 3, ('GID', game), ('GSTA', 130))
        for o in others:
            o.ask(4, 9, ('GID', 0), ('USER', [('EXID', host.id), ('ID', 0)]))         # (as after an invitation)
        host.ask(4, 3, ('GID', game), ('GSTA', 131))
        return game

    try:
        ann, ben, cat = Game('Ann'), Game('Ben'), Game('Cat')
        r = ann.ask(7, 4, ('NAME', 'playerstats'))[1]
        names = [c['NAME'] for c in r['STAT']]
        check('results: the statistics there are', len(names) > 10 and 'WINS' in names and own(ann)['WINS'] == '0' and own(ann)['BEST9'] == '-', (names, own(ann)))
        game = match(ann, ben)
        check('results: nothing from who was not there', report(cat, game, {ann: 1, cat: 500}, HOLS=9, STRK=1) != 0)
        ann.news.clear()
        e = report(ann, game, {ann: 460, ben: 457}, HOLS=9, STRK=40, BIRD=2, LDRV=290)
        r = ann.told(28, 114)
        check('results: the game hears that it is in', e == 0 and r and r['GRID'] == game and r['EROR'] == 0, (e, r))
        report(ann, game, {ann: 460, ben: 457}, HOLS=9, STRK=40, BIRD=2, LDRV=290)
        report(ben, game, {ann: 460, ben: 457}, HOLS=9, STRK=43, BIRD=1, LDRV=301)
        ben.ask(4, 11, ('GID', game), ('PID', ben.id), ('REAS', 6))
        a, b = own(ann), own(ben)
        check('results: won, and counted once', (a['ROUNDS'], a['WINS'], a['LOSSES'], a['BIRDIES'], a['BEST9'], a['DRIVE']) == ('1', '1', '0', '2', '40', '290'), a)
        check('results: lost, but he has not left', (b['ROUNDS'], b['WINS'], b['LOSSES'], b['QUITS'], b['BEST9'], b['BEST18']) == ('1', '0', '1', '0', '43', '-'), b)
        ann.ask(4, 11, ('GID', game), ('PID', ann.id), ('REAS', 6))
        game = match(ann, ben, cat)
        ben.ask(4, 11, ('GID', game), ('PID', ben.id), ('REAS', 6))
        b = own(ben)
        check('results: who leaves has lost', (b['ROUNDS'], b['LOSSES'], b['QUITS'], b['BEST9']) == ('2', '2', '1', '43'), b)
        report(ann, game, {ann: 457, ben: 499, cat: 457}, HOLS=9, STRK=43)
        report(cat, game, {ann: 457, ben: 499, cat: 457}, HOLS=9, STRK=43)
        a, c = own(ann), own(cat)
        check('results: and the others play on; the same score is a tie', a['TIES'] == c['TIES'] == '1' and a['WINPCT'] == '50%' and a['BEST9'] == '40', (a, c))
        ann.ask(4, 11, ('GID', game), ('PID', ann.id), ('REAS', 6))
        a, b = own(ann), own(ben)
        game = match(ann, ben)
        ben.ask(4, 29, ('GID', game), ('TARG', ([('PID', ann.id), ('STAT', 0)],)))
        ann.ask(4, 11, ('GID', game), ('PID', ann.id), ('REAS', 6))
        check('results: a host who is gone is not the fault of his guest', own(ann) == a and own(ben) == b, (own(ann), own(ben)))
        game = match(ann, ben)
        ann.ask(4, 29, ('GID', game), ('TARG', ([('PID', ben.id), ('STAT', 0)],)))
        ann.ask(4, 11, ('GID', game), ('PID', ann.id), ('REAS', 6))
        a2 = own(ann)
        check('results: a guest who is gone has lost, and the host has won', own(ben)['QUITS'] == '2' and (int(a2['WINS']), int(a2['ROUNDS']), a2['QUITS'], a2['BEST9']) == (int(a['WINS']) + 1, int(a['ROUNDS']) + 1, a['QUITS'], a['BEST9']), (a, a2, own(ben)))
        game, b2 = match(ann, ben), own(ben)
        report(ben, game, {ann: 500, ben: 500}, HOLS=0, STRK=0, QUIT=1)                 # as the pause menu's Quit does it
        ben.ask(4, 11, ('GID', game), ('PID', ben.id), ('REAS', 6))
        ann.ask(4, 11, ('GID', game), ('PID', ann.id), ('REAS', 6))
        a3, b3 = own(ann), own(ben)
        check('results: the same for who quits in the menu', int(a3['WINS']) == int(a2['WINS']) + 1 and a3['LOSSES'] == a2['LOSSES'] and (int(b3['LOSSES']), int(b3['QUITS']), int(b3['ROUNDS'])) == (int(b2['LOSSES']) + 1, int(b2['QUITS']) + 1, int(b2['ROUNDS']) + 1), (a2, a3, b2, b3))
        game = match(ann, ben, cat)
        report(ben, game, {ann: 480, ben: 500, cat: 470}, HOLS=1, STRK=5, QUIT=1)
        ben.ask(4, 11, ('GID', game), ('PID', ben.id), ('REAS', 6))
        report(ann, game, {ann: 455, ben: 500, cat: 450}, HOLS=9, STRK=45)
        a4 = own(ann)
        check('results: the score of who has quit does not count against the others', int(a4['WINS']) == int(a3['WINS']) + 1, (a3, a4))
        report(cat, game, {ann: 455, ben: 500, cat: 450}, HOLS=9, STRK=50)
        ann.ask(4, 11, ('GID', game), ('PID', ann.id), ('REAS', 6))
        a2 = own(ann)
        check('results: nobody wins twice', a2 == a4, (a4, a2))
        game, b = match(ann, ben), own(ben)
        ann.ask(4, 11, ('GID', game), ('PID', ann.id), ('REAS', 6))
        b2, a3 = own(ben), own(ann)
        check('results: a host who leaves has lost, and his guest has won', int(b2['WINS']) == int(b['WINS']) + 1 and int(a3['LOSSES']) == int(a2['LOSSES']) + 1 and a3['WINS'] == a2['WINS'], (b, b2, a3))
        dan = Game('Dan')
        game = match(dan, ben)
        ben.ask(4, 29, ('GID', game), ('TARG', ([('PID', dan.id), ('STAT', 0)],)))
        check('results: the host cannot be reached: nothing yet', own(ben) == b2, own(ben))
        dan.p.s.close()                         # his PC is off
        for _ in range(60):
            own(ann), own(cat)                  # (still there)
            if own(ben) != b2: break
            time.sleep(1)
        b3 = own(ben)
        check('results: he is gone from here too: his guest has won', int(b3['WINS']) == int(b2['WINS']) + 1 and b3['QUITS'] == b2['QUITS'] and b3['LOSSES'] == b2['LOSSES'], (b2, b3))
        a, b = own(ann), own(ben)
        game = match(ann, ben, ranked=False)
        ann.news.clear()
        e = report(ann, game, {ann: 460, ben: 457}, HOLS=9, STRK=20)
        ben.ask(4, 11, ('GID', game), ('PID', ben.id), ('REAS', 6))
        check('results: an unranked match does not count', e == 0 and ann.told(28, 114) and own(ann) == a and own(ben) == b, (own(ann), own(ben)))
        ann.news.clear()
        e, r = ann.ask(7, 17, ('NAME', 'main'))
        tree = [ann.told(7, 51)]
        while tree[-1] and not tree[-1]['LAST']:
            tree.append(ann.told(7, 51))
        check('leaderboards: which there are', e == 0 and tree[-1] and tree[0]['CHDS'] == 2 and [tree[n['CHDS'] - 1]['NAME'] for n in (tree[0], tree[tree[0]['CHDS'] - 1])] == ['MATCHES', 'MATCHES.'] and tree[-1]['NAME'] == 'LB_DRIVE' and tree[-1]['CHDS'] == 0, tree)
        r = ann.ask(7, 12, ('COUN', 10), ('NAME', 'LB_BEST9'), ('STRT', 1))[1]['LDLS']
        check('leaderboards: the best first', [(x['RANK'], x['ENAM'], x['RSTA']) for x in r] == [(1, 'Ann', '40'), (2, 'Ben', '43'), (2, 'Cat', '43')], r)
        r = ann.ask(7, 13, ('CENT', ben.id), ('COUN', 1), ('NAME', 'LB_DRIVE'))[1]['LDLS']
        check('leaderboards: around a player', [(x['RANK'], x['ENAM']) for x in r] == [(1, 'Ben')], r)
        r = ann.ask(7, 14, ('IDLS', (cat.id, ann.id)), ('NAME', 'LB_BEST9'))[1]['LDLS']
        check('leaderboards: friends alone, with their real ranks', [(x['RANK'], x['ENAM']) for x in r] == [(1, 'Ann'), (2, 'Cat')], r)
        check('leaderboards: one that is not there', ann.ask(7, 12, ('COUN', 10), ('NAME', 'x'), ('STRT', 1))[0] != 0)
        time.sleep(5.5)
        stop(server)
        server = start(program, data)
        ann = Game('Ann', ann.p.secret)
        check('results: still there after a restart', own(ann) == a, (a, own(ann)))
    finally:
        if server.poll() is None:
            stop(server)
        shutil.rmtree(data, ignore_errors=True)


def nhl11(program):
    """What is different in a game of 2010: team sizes as a list, results as text."""
    data = tempfile.mkdtemp(prefix='fourthdown-test-')
    server = start(program, data)

    def report(who, number, kind=1, **scores):
        all = {str(p.id): dict(his, SCORE=str(his['SCORE']), NAME=p.p.name, TEAM_NAME='A TEAM') for p, his in ((games[n], v) for n, v in scores.items())}
        return who.ask(12, 1, ('ATRB', {'OT': '0'}), ('FNSH', 1), ('GRID', number), ('GTYP', kind), ('PRCS', 1),
                       ('RPRT', ('by number', *sum(((int(k), [('RPRT', v)]) for k, v in all.items()), ()))))[0]

    try:
        ann, ben = Game('Ann', title=NHL11), Game('Ben', title=NHL11)
        games = {'ann': ann, 'ben': ben}
        r = ann.ask(9, 4, ('LANG', 0), ('LSID', ('SOME_TEXT',)))
        check('nhl11: a text that is not there is empty, and not an error', r[0] == 0 and r[1]['SMAP'] == {'SOME_TEXT': ''}, r)
        r = ann.ask(9, 10, ('KEY', 'FirstTimeFlag'), ('UID', 0))
        check('nhl11: a setting he has not saved yet is as for a new player', r[0] == 0 and r[1]['DATA'] == '0', r)
        r = ann.ask(0x7802, 13, ('LTYP', 1), ('ULST', ([('ID', 0), ('NAME', 'Ben')], [('ID', 0), ('NAME', 'Nobody')])))
        check('nhl11: a player by his name', r[0] == 0 and [u['USER']['ID'] for u in r[1]['ULST']] == [ben.id], r)
        ann.look(OSDK_gameMode='1')
        ben.look(OSDK_gameMode='1')
        host, t = ann, ann.told(4, 20)
        if not t:
            host, t = ben, ben.told(4, 20)
        check('nhl11: two who search get a match, and its team sizes are no number', t and 'TCAP' not in t['GAME'], t)
        game = ann.ask(4, 1, ('GSET', 0x2F), ('GVER', 'v1'), ('PCAP', (2, 0)))[1]['GID']
        ann.ask(4, 15, ('GID', game), ('XSES', 'x'))
        ann.ask(4, 3, ('GID', game), ('GSTA', 130))
        ben.ask(4, 9, ('GID', game))
        ann.ask(4, 3, ('GID', game), ('GSTA', 131))
        ann.news.clear()
        his = {'ann': {'SCORE': 2, 'SHOTS': '10', 'PASSCOMP': '5', 'PASSCHANCE': '47', 'QUIT': '0'}, 'ben': {'SCORE': 1, 'SHOTS': '8', 'QUIT': '0'}}
        e = report(ann, game, **his)
        r = ann.told(12, 114)
        check('nhl11: the game hears that its result is in', e == 0 and r and r['GRID'] == game and r['FNL'] == 1, (e, r))
        report(ann, game, **his)
        report(ben, game, **his)
        ben.ask(4, 11, ('GID', game), ('PID', ben.id), ('REAS', 6))
        names = [c['NAME'] for c in ann.ask(7, 4, ('NAME', 'playerstats'))[1]['STAT']]
        own = lambda who: dict(zip(names, who.ask(7, 5, ('EID', (who.id,)), ('NAME', 'playerstats'))[1]['KSSV']['No_Scope_Defined']['STAT'][0]['STAT']))
        a, b = own(ann), own(ben)
        check('nhl11: won, once, with what he did', [a[k] for k in ('GAMES', 'WINS', 'GF', 'GA', 'SHOTS', 'SHOTPCT', 'PASSPCT')] == ['1', '1', '2', '1', '10', '20%', '11%'], a)
        check('nhl11: and lost', [b[k] for k in ('GAMES', 'WINS', 'LOSSES', 'QUITS', 'GF', 'GA')] == ['1', '0', '1', '0', '1', '2'], b)
        r = ann.ask(7, 12, ('COUN', 10), ('NAME', 'LB_WINS'), ('STRT', 1))[1]['LDLS']
        check('nhl11: a leaderboard', [x['ENAM'] for x in r] == ['Ann', 'Ben'], r)
        c = ann.ask(7, 10, ('LBID', 0), ('NAME', 'LB_WINS'))[1]['LIST']
        by = {x['META'].split('|')[5]: v for x, v in zip(c, r[0]['STAT'])}
        check('nhl11: with what the card beside it shows', len(c) == len(r[0]['STAT']) and [by[k] for k in '12345678'] == ['1', 'Ann', '2', '2', '1', '0', '0', '0'], (c, r))
        r = ann.ask(0x7802, 13, ('LTYP', 1), ('ULST', ([('ID', 0), ('NAME', 'Ann')], [('ID', 0), ('NAME', 'Ben')])))[1]['ULST']
        r = {u['USER']['NAME']: {k & 0xFFFF: v for k, v in u['EDAT']['DMAP'].items() if k >> 16 == 7} for u in r}
        check('nhl11: and what stands beside his name', r == {'Ann': {2: 1, 3: 0, 8: 1, 11: 2, 12: 0}, 'Ben': {2: 0, 3: 1, 8: 2, 11: 1, 12: 0}}, r)
        ann.look(OSDK_gameMode='2')
        ben.look(OSDK_gameMode='2')
        game = ann.ask(4, 1, ('ATTR', {'OSDK_gameMode': '2'}), ('GSET', 0x2F), ('GVER', 'v1'), ('PCAP', (2, 0)))[1]['GID']
        ann.ask(4, 15, ('GID', game), ('XSES', 'x'))
        ann.ask(4, 3, ('GID', game), ('GSTA', 130))
        ben.ask(4, 9, ('GID', game))
        ann.ask(4, 3, ('GID', game), ('GSTA', 131))
        ben.ask(4, 11, ('GID', game), ('PID', ben.id), ('REAS', 6))
        columns = [c['NAME'] for c in ann.ask(7, 4, ('NAME', 'shootout'))[1]['STAT']]
        so = dict(zip(columns, ben.ask(7, 5, ('EID', (ben.id,)), ('NAME', 'shootout'))[1]['KSSV']['No_Scope_Defined']['STAT'][0]['STAT']))
        check('nhl11: who leaves a shootout has lost a shootout, and no game', (so['SOLOSSES'], so['SOQUITS']) == ('1', '1') and own(ben)['LOSSES'] == '1', (so, own(ben)))
        ann.ask(4, 11, ('GID', game), ('PID', ann.id), ('REAS', 6))
        # who quits is told of by the other before he can say it, and then says that he has won
        ann.look(OSDK_gameMode='1')
        ben.look(OSDK_gameMode='1')
        game = ann.ask(4, 1, ('ATTR', {'OSDK_gameMode': '1'}), ('GSET', 0x2F), ('GVER', 'v1'), ('PCAP', (2, 0)))[1]['GID']
        ann.ask(4, 15, ('GID', game), ('XSES', 'x'))
        ann.ask(4, 3, ('GID', game), ('GSTA', 130))
        ben.ask(4, 9, ('GID', game))
        ann.ask(4, 3, ('GID', game), ('GSTA', 131))
        a, b = own(ann), own(ben)
        ann.ask(4, 3, ('GID', game), ('GSTA', 4))
        report(ann, game, ann={'SCORE': 3, 'QUIT': '0'}, ben={'SCORE': 0, 'QUIT': '1'})
        ann.ask(4, 11, ('GID', game), ('PID', ann.id), ('REAS', 6))
        report(ben, game, ann={'SCORE': 0, 'QUIT': '0', 'DISC': '1'}, ben={'SCORE': 3, 'QUIT': '0'})
        more = lambda new, old: [int(new[k]) - int(old[k]) for k in ('GAMES', 'WINS', 'LOSSES', 'QUITS')]
        a, b = more(own(ann), a), more(own(ben), b)
        check('nhl11: who quits has lost, whatever he says when the other has told of it', (a, b) == ([1, 1, 0, 0], [1, 0, 1, 1]), (a, b))
        # a session among friends (nobody has a public place), and then made public
        game = ann.ask(4, 1, ('ATTR', {'OSDK_gameMode': '1'}), ('GSET', 4), ('GVER', 'v1'), ('PCAP', (0, 2)), ('SLOT', 1))[1]['GID']
        ann.ask(4, 15, ('GID', game), ('XSES', 'x'))
        ann.ask(4, 3, ('GID', game), ('GSTA', 130))
        ann.ask(4, 5, ('GID', game), ('PCAP', (1, 1)))
        ann.ask(4, 4, ('GID', game), ('GSET', 15))
        ben.news.clear()
        ben.look(OSDK_gameMode='1')
        t = ben.told(4, 20)
        check('nhl11: a session that was made public is found', t and t['GAME']['GID'] == game, t)
        ben.news.clear()
        ann.ask(4, 11, ('GID', game), ('PID', ann.id), ('REAS', 6))
        t = ben.told(4, 40, want=lambda b: b['PID'] == ben.id)
        check('nhl11: when the one who opened it goes, the other hears that he is out too', t and (t['GID'], t['PID'], t['REAS']) == (game, ben.id, 5), t)
    finally:
        if server.poll() is None:
            stop(server)
        shutil.rmtree(data, ignore_errors=True)


def discord(program):
    fake = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Discord)
    threading.Thread(target=fake.serve_forever, daemon=True).start()
    os.environ['FOURTHDOWN_DISCORD_TEST'] = 'http://127.0.0.1:%d' % fake.server_port
    data = tempfile.mkdtemp(prefix='fourthdown-test-')
    sid, old = os.urandom(16), os.urandom(32)
    with open(os.path.join(data, 'accounts.txt'), 'w', newline='\n') as f:       # Veteran is from before Discord
        f.write('fourthdown-server 1\nid %s\nnext 2\nplayer %d %s 20000 Veteran\nstat %d 1 2 1 5\nend\n' % (sid.hex(), 0x0009000000000001, mac(old, sid).hex(), 0x0009000000000001))
    with open(os.path.join(data, 'discord.txt'), 'w') as f:
        f.write('id 1234567890123456789\n')
    half = start(program, data)
    check('a discord.txt without a secret is told', half.wait(5) == 1)
    with open(os.path.join(data, 'discord.txt'), 'w', encoding='utf-8') as f:
        f.write('\ufeffid = 1234567890123456789\nsecret = s3cr+t/&=\n')
    server = start(program, data, '--address', 'Play.Example.com,other.example.com')
    try:
        ann = Player('Whatever')
        check('Discord: a PC that is not linked is sent there', not ann.login() and ann.why == NEEDS_DISCORD, ann.why)
        check('who am I: nobody yet', ann.link(0) == (NEEDS_DISCORD, '') and ann.app == 1234567890123456789, ann.app)
        r = ann.link(1, Discord.code(77, 'ann_the.first'))
        check('linked, with the name from Discord', r == (LV_OK, 'ann-the.first'), r)
        check('Discord is asked in the form it wants', Discord.asked[0][2].startswith('DiscordBot (https://') and Discord.asked[-1][0].endswith('/revoke') and not Discord.tokens)
        check('she signs in, whatever name she types', ann.login() and ann.called == 'ann-the.first', ann.why)
        check('who am I', ann.link(0) == (LV_OK, 'ann-the.first'))
        n = len(Discord.asked)
        ann.plain(LINK, ann.last)
        other = Player('x')
        other.plain(LINK, ann.last)
        check('a question that somebody else repeats', other.raw(0.5) is None)
        r = other.link(0, proof=os.urandom(32))
        check('nobody learns who another key is', r[0] == NEEDS_DISCORD)

        # codes that are not for this
        thief = Player('thief')
        kept = []
        def spy(challenge):
            kept.append(Discord.code(77, 'ann_the.first')(challenge))
            return 'nothing'
        r = thief.link(1, spy)
        check('a code that Discord does not know', r[0] == NO_DISCORD, r)
        r = thief.link(1, lambda c: kept[0])
        check('a code made for another try', r[0] == NO_DISCORD, r)
        r = thief.link(1, Discord.code(77, 'ann_the.first'), host='evil.example.com', said='play.example.com')
        check('a code from a false server that passes it on', r[0] == NO_DISCORD, r)
        r = thief.link(1, Discord.code(77, 'ann_the.first'), host='evil.example.com')
        check('or gives its own address', r[0] == WRONG_ADDRESS, r)
        r = thief.link(1, Discord.code(77, 'ann_the.first'), verifier=os.urandom(32))
        check('a code with another key put in', r[0] == NO_DISCORD, r)
        check('the thief has got nothing', not thief.login() and thief.why == NEEDS_DISCORD and ann.alive())

        # names
        ben = Player('ben')
        check('a long name is cut', ben.link(1, Discord.code(78, 'a_very_long_name_indeed'))[1] == 'a-very-long-nam')
        r = Player('c').link(1, Discord.code(79, 'a_very_long_name_too'))
        check('and a second one like it gets a number', r == (LV_OK, 'a-very-long-na2'), r)
        r = Player('d').link(1, Discord.code(80, '\u65e5\u672c'))
        check('letters the game does not have', r == (LV_OK, 'player'), r)
        r = Player('Veteran', secret=old).link(1, Discord.code(81, 'vet'))
        vet = Player('', secret=old)
        check('a player from before Discord keeps his account', r == (LV_OK, 'vet') and vet.login() and vet.xuid == 0x0009000000000001, r)
        vet.say(STATS_GET, struct.pack('<IQ', 5, vet.xuid) + struct.pack('<IHBQ', 1, 2, 0, 0))
        check('and his records', vet.wait(STATS_ARE) == struct.pack('<IIHBQ', 5, 1, 2, 1, 5))

        # a second PC, a lost key, another name on Discord
        ann2 = Player('')
        Discord.slow = 1.5
        t = time.time()
        r = ann2.link(1, Discord.code(77, 'Ann.new'))
        check('a second PC, and a new name on Discord; meanwhile the others play on', r == (LV_OK, 'Ann.new') and ann.alive(), r)
        Discord.slow = 0
        check('it is the same player', ann2.login() and ann2.xuid == ann.xuid and ann2.called == 'Ann.new')
        check('a PC is unlinked', ann2.link(2)[0] == NEEDS_DISCORD and not Player('', secret=ann2.secret).login())
        check('the other one is not', Player('', secret=ann.secret).login())
        with open(os.path.join(data, 'banned.txt'), 'w') as f:
            f.write('ann.new\n')
        time.sleep(1.5)
        r = Player('').link(1, Discord.code(77, 'innocent'))
        check('banned: no new PC and no new name helps', r[0] == BANNED, r)
        check('and the old PC neither', not Player('', secret=ann.secret).login())
        os.remove(os.path.join(data, 'banned.txt'))
        time.sleep(5.5)
        stop(server)
        server = start(program, data, '--closed')
        ann3 = Player('', secret=ann.secret)
        check('after a restart she is known', ann3.login() and ann3.xuid == ann.xuid and ann3.called == 'Ann.new', ann3.why)
        r = Player('').link(1, Discord.code(99, 'late'))
        check('--closed: nobody new from Discord', r[0] == CLOSED, r)
        fake.shutdown()
        fake.server_close()
        r = ann3.link(1, lambda c: 'code')
        check('Discord does not answer', r[0] == NO_DISCORD, r)
        r = [ann3.alive() and ann3.link(1, lambda c: 'code')[0] for _ in range(20)]
        check('not too many tries from one address', LATER in r, r)
        junk = random.Random(6)
        for i in range(300):
            ann3.plain(LINK, junk.randbytes(373 if i % 2 else junk.choice([0, 1, 200, 372, 374, 900])))
        check('rubbish instead of a sign-in', server.poll() is None and ann3.alive())
        log = open(os.path.join(data, 'log.txt')).read()
        check('no secret in the log', 's3cr' not in log and '77' not in log.replace('1234567890123456789', '').split('players sign in')[1].split('\n')[0])
    finally:
        if server.poll() is None:
            stop(server)
        del os.environ['FOURTHDOWN_DISCORD_TEST']
        shutil.rmtree(data, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
