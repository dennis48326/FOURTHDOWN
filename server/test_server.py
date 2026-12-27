#!/usr/bin/env python3
"""Tests a fourthdown-server from outside, with a client of its own (Python's hashlib, not live_proto.c).

    python test_server.py <path of the fourthdown-server program>

Starts the program on 127.0.0.1 with an empty data folder and stops it again. About a minute. Needs Python 3.8, nothing else.
"""
import base64, hashlib, hmac, http.server, json, os, random, shutil, socket, struct, subprocess, sys, tempfile, threading, time, urllib.parse

MAGIC, MEET = 0x3156444C, 0x4D56444C
HELLO, COOKIE, LOGIN, REFUSED, WELCOME, ACK, BYE, LINK, LINKED = range(1, 10)
(SESSION, SESSION_END, SEARCH, PRESENCE, FRIEND, INVITE, TELL, MATCH, STATS_PUT, STATS_GET, BOARD_GET, RATE) = range(32, 44)
(SESSION_IS, FOUND, FOUND_END, FRIEND_IS, TOLD, MATCH_KEY, STATS_ARE, KICK, NEWS, BOARD_IS) = range(64, 74)
OTHER_VERSION, NAME_TAKEN, BAD_NAME, NO_ACCOUNT, CLOSED, FULL, BANNED, ELSEWHERE, LOST, LATER, NEEDS_DISCORD, WAIT, NO_DISCORD, WRONG_ADDRESS, OTHER_GAME = range(3, 18)
LV_OK = 0
HEAD = struct.Struct('<IIIIIB')
PORT = 32177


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
    news(program)
    boards(program)
    games(program)
    hockey(program)
    limits(program)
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
