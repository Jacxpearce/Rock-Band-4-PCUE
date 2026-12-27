// Local Band: friends play as local players 2 to 4 of the host's own game. Their games send their controllers here, the
// host's game sends its picture and what song it plays, and this passes them on without looking into them (the game's
// side: local_band.cpp).
//
//     GET /rb4pc/band   Upgrade: rb4pc-band   X-Role: host | guest   Authorization: Basic (a guest's account)
//
// Then messages both ways: length (4 bytes, of what follows), kind (1), seat (1), what is carried.
import { isThisPc } from './network.mjs';

const Kind = { Here: 2, Gone: 3, Host: 4 }; // this server's own. The others go from game to game
const isOwn = (kind) => kind >= Kind.Here && kind <= Kind.Host;
const SEATS = [1, 2, 3];
const MAX_FROM_HOST = 1024 * 1024;
const MAX_FROM_GUEST = 8192;
const MAX_WAITING = 4 * 1024 * 1024; // for a guest whose connection does not keep up

function pack(kind, seat, data = Buffer.alloc(0)) {
  const head = Buffer.alloc(6);
  head.writeUInt32LE(data.length + 2, 0);
  head[4] = kind;
  head[5] = seat;
  return Buffer.concat([head, data]);
}

// Calls `take(kind, seat, data)` for each message. A connection that says something impossible ends.
function read(socket, first, limit, take) {
  let rest = first;
  const work = () => {
    while (rest.length >= 4) {
      const length = rest.readUInt32LE(0);
      if (length < 2 || length > limit) {
        socket.destroy();
        return;
      }
      if (rest.length < 4 + length) {
        return;
      }
      take(rest[4], rest[5], rest.subarray(6, 4 + length));
      rest = rest.subarray(4 + length);
    }
  };
  socket.on('data', (data) => {
    rest = rest.length ? Buffer.concat([rest, data]) : data;
    work();
  });
  work();
}

export class LocalBand {
  constructor({ db, log }) {
    Object.assign(this, { db, log });
    this.sockets = new Set();
    this.host = null;
    this.guests = new Map(); // seat -> { name, socket }
  }

  async upgrade(request, socket, head) {
    this.sockets.add(socket);
    socket.on('error', () => {});
    socket.once('end', () => socket.destroy()); // Node's HTTP server leaves its own half open
    socket.once('close', () => this.sockets.delete(socket));
    const refuse = (status) => socket.end(`HTTP/1.1 ${status}\r\nConnection: close\r\nContent-Length: 0\r\n\r\n`);
    if (request.url !== '/rb4pc/band' || request.headers.upgrade !== 'rb4pc-band') {
      refuse('404 Not Found');
      return;
    }
    const isHost = request.headers['x-role'] === 'host';
    let name = null;
    if (isHost) {
      if (!isThisPc(socket)) {
        refuse('403 Forbidden');
        return;
      }
    } else {
      const [, basic] = /^Basic (.+)$/.exec(request.headers.authorization ?? '') ?? [];
      const [id, ...password] = Buffer.from(basic ?? '', 'base64').toString('utf8').split(':');
      const account = id && await this.db.checkPassword(id, password.join(':'));
      if (!account) {
        refuse('401 Unauthorized');
        return;
      }
      name = account.online_id;
      if (socket.destroyed) {
        return;
      }
    }
    socket.setNoDelay(true);
    if (isHost) {
      this.#host(socket, head);
      return;
    }
    // Their game started again before the old connection was known to be over.
    [...this.guests.values()].find((guest) => guest.name === name)?.leave();
    const seat = SEATS.find((s) => !this.guests.has(s));
    if (!seat) {
      refuse('503 Service Unavailable');
      return;
    }
    this.#guest(socket, head, seat, name);
  }

  #accept(socket) {
    socket.write('HTTP/1.1 101 Switching Protocols\r\nConnection: Upgrade\r\nUpgrade: rb4pc-band\r\n\r\n');
  }

  #host(socket, head) {
    this.host?.destroy();
    this.host = socket;
    this.#accept(socket);
    this.log('band', 'host_here');
    for (const [seat, guest] of this.guests) {
      socket.write(pack(Kind.Here, seat, Buffer.from(guest.name)));
      guest.socket.write(pack(Kind.Host, seat, Buffer.from([1])));
    }
    socket.once('close', () => {
      if (this.host !== socket) {
        return;
      }
      this.host = null;
      this.log('band', 'host_gone');
      for (const [seat, guest] of this.guests) {
        guest.socket.write(pack(Kind.Host, seat, Buffer.from([0])));
      }
    });
    read(socket, head, MAX_FROM_HOST, (kind, seat, data) => {
      const to = this.guests.get(seat)?.socket;
      if (!isOwn(kind) && to && to.writableLength < MAX_WAITING) {
        to.write(pack(kind, seat, data));
      }
    });
  }

  #guest(socket, head, seat, name) {
    const guest = {
      name,
      socket,
      leave: () => {
        if (this.guests.get(seat) !== guest) {
          return;
        }
        this.guests.delete(seat);
        socket.destroy();
        this.host?.write(pack(Kind.Gone, seat));
        this.log('band', 'guest_gone', { online_id: name, seat });
      },
    };
    this.guests.set(seat, guest);
    this.#accept(socket);
    this.log('band', 'guest_here', { online_id: name, seat });
    this.host?.write(pack(Kind.Here, seat, Buffer.from(name)));
    socket.write(pack(Kind.Host, seat, Buffer.from([this.host ? 1 : 0])));
    socket.once('close', guest.leave);
    read(socket, head, MAX_FROM_GUEST, (kind, _, data) => {
      if (!isOwn(kind)) {
        this.host?.write(pack(kind, seat, data));
      }
    });
  }

  close() {
    this.sockets.forEach((socket) => socket.destroy());
  }
}
