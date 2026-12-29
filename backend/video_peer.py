# SPDX-FileCopyrightText: 2026 goverclock
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
"""One authenticated offer grants a short-lived DataChannel for one immutable file."""
import asyncio
import json
import os

from aiortc import RTCConfiguration, RTCIceServer, RTCPeerConnection, RTCSessionDescription

MAX_RANGE = 32 * 1024 * 1024
IDLE_SECONDS = 120
SEND_STALL_SECONDS = 30
CLOSE_SECONDS = 3


def consume_result(task):
    if not task.cancelled():
        task.exception()


async def finish_peer(peer):
    close = asyncio.create_task(peer.close())
    done, _ = await asyncio.wait({close}, timeout=CLOSE_SECONDS)
    if done and not close.cancelled() and close.exception() is None:
        return

    close.cancel()
    close.add_done_callback(consume_result)
    if peer.sctp is None:
        return
    ice = peer.sctp.transport.transport
    # aiortc 1.14 may be stuck before it reaches ICE. Abort the pinned
    # aioice transport's UDP sockets before attempting its normal teardown.
    for protocol in tuple(ice._connection._protocols):
        if protocol.transport is not None:
            protocol.transport.abort()
    cleanup = asyncio.create_task(ice.stop())
    done, _ = await asyncio.wait({cleanup}, timeout=CLOSE_SECONDS)
    if not done:
        cleanup.cancel()
    cleanup.add_done_callback(consume_result)


class PeerHost:
    def __init__(self):
        self.loop = asyncio.get_running_loop()
        self.peers = set()
        self.closers = set()

    async def shutdown(self):
        await asyncio.gather(*(close() for close in tuple(self.closers)))

    async def answer(self, entry, offer):
        if len(self.peers) >= 4:
            raise ValueError('busy')
        path, signature, digest = entry
        peer = RTCPeerConnection(RTCConfiguration(iceServers=[RTCIceServer('stun:stun.cloudflare.com:3478')]))
        self.peers.add(peer)
        stream = None
        worker = None
        idle_timer = None
        idle_deadline = 0.0
        closing = False
        async def close():
            nonlocal closing
            if closing:
                return
            closing = True
            startup_timer.cancel()
            if idle_timer is not None:
                idle_timer.cancel()
            if worker and not worker.done():
                worker.cancel()
            try:
                if stream:
                    stream.close()
                await finish_peer(peer)
            finally:
                self.peers.discard(peer)
                self.closers.discard(close)
        self.closers.add(close)
        def stop():
            self.loop.create_task(close())
        startup_timer = self.loop.call_later(45, stop)

        def check_idle_timer():
            nonlocal idle_timer
            if self.loop.time() < idle_deadline:
                idle_timer = self.loop.call_at(idle_deadline, check_idle_timer)
            else:
                stop()

        def renew_idle_timer():
            nonlocal idle_timer, idle_deadline
            if closing:
                return
            idle_deadline = self.loop.time() + IDLE_SECONDS
            if idle_timer is None:
                idle_timer = self.loop.call_at(idle_deadline, check_idle_timer)
        @peer.on('connectionstatechange')
        async def state_changed():
            if peer.connectionState in ('failed','closed'):
                stop()
        @peer.on('datachannel')
        def channel_created(ch):
            nonlocal stream
            if ch.label != 'hub-original-v1' or stream is not None:
                stop()
                return
            startup_timer.cancel()
            renew_idle_timer()
            try:
                stream = path.open('rb')
            except OSError:
                stop()
                return
            ch.on('close', stop)
            async def send(start, count):
                try:
                    st = os.fstat(stream.fileno())
                    if (st.st_size,st.st_mtime_ns,st.st_ino) != signature:
                        raise ValueError('changed')
                    stream.seek(start)
                    ch.send(json.dumps({'id':digest,'at':start,'n':count}))
                    while count:
                        queued = ch.bufferedAmount
                        deadline = self.loop.time() + SEND_STALL_SECONDS
                        while ch.bufferedAmount > 262144:
                            if ch.bufferedAmount < queued:
                                queued = ch.bufferedAmount
                                deadline = self.loop.time() + SEND_STALL_SECONDS
                            if self.loop.time() >= deadline:
                                raise TimeoutError('data channel stopped draining')
                            await asyncio.sleep(.008)
                        block = stream.read(min(16384,count))
                        if not block:
                            raise EOFError()
                        ch.send(block)
                        count -= len(block)
                        renew_idle_timer()
                except Exception:
                    stop()
            @ch.on('message')
            def request(message):
                nonlocal worker
                try:
                    if not isinstance(message,str) or len(message)>160 or (worker and not worker.done()):
                        raise ValueError('request')
                    q=json.loads(message)
                    start,count=q['at'],q['n']
                    if type(start) is not int or type(count) is not int or start<0 or not 1<=count<=MAX_RANGE or start+count>signature[0]:
                        raise ValueError('range')
                    renew_idle_timer()
                    worker=self.loop.create_task(send(start,count))
                except (KeyError,TypeError,ValueError):
                    stop()
        try:
            await peer.setRemoteDescription(RTCSessionDescription(sdp=offer,type='offer'))
            await peer.setLocalDescription(await peer.createAnswer())
            return {'sdp':peer.localDescription.sdp,'max_range':MAX_RANGE}
        except BaseException:
            await close()
            raise
