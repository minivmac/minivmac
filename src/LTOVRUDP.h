/*
	LTOVRUDP.h

	Copyright (C) 2012 Michael Fort, Paul C. Pratt, Rob Mitchelmore

	You can redistribute this file and/or modify it under the terms
	of version 2 of the GNU General Public License as published by
	the Free Software Foundation.  You should have received a copy
	of the license along with this file; see the file COPYING.

	This file is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	license for more details.
*/

/*
	LocalTalk OVeR User Datagram Protocol

	LToUDP-U Extension: Wi-Fi access points tend to hold multicast
	frames until the next beacon and never resend them. This extension
	documented at https://gate.crashing.org/~benh/LToUDP-U.txt enables
	the opportunistic use of unicast between peers and is backwards
	compatible.
*/


#if ! LT_MayHaveEcho
include <ifaddrs.h>
#endif


#define UDP_dolog (dbglog_HAVE && 0)

#ifndef use_winsock
#define use_winsock 0
#endif

#if use_winsock
#define my_INVALID_SOCKET INVALID_SOCKET
#define my_SOCKET SOCKET
#define my_closesocket closesocket
#define socklen_t int
#else
#define my_INVALID_SOCKET (-1)
#define my_SOCKET int
#define my_closesocket close
#endif

#if UDP_dolog
LOCALPROC dbglog_writeSockErr(char *s)
{
	dbglog_writeCStr(s);
	dbglog_writeCStr(": err ");
#if use_winsock
	dbglog_writeNum(WSAGetLastError());
#else
	dbglog_writeNum(errno);
	dbglog_writeCStr(" (");
	dbglog_writeCStr(strerror(errno));
	dbglog_writeCStr(")");
#endif
	dbglog_writeReturn();
}
#endif

/*
	Transmit buffer for localtalk data and its metadata
*/
LOCALVAR ui3b tx_buffer[4 + LT_TxBfMxSz] =
	"pppp";


/*
	Receive buffer for LocalTalk data and its metadata
*/
LOCALVAR unsigned int rx_buffer_allocation = 1800;

LOCALVAR my_SOCKET sock_fd = my_INVALID_SOCKET;
LOCALVAR blnr udp_ok = falseblnr;

/*
	The unicast socket, used for all sends. It will receive
	unicast packets from friendly peers as well.
*/
LOCALVAR my_SOCKET uni_fd = my_INVALID_SOCKET;
LOCALVAR blnr uni_ok = falseblnr;

#define LTU_Port 1954
#define LTU_ProbeType 0x00
#define LTU_ProbeLen 7 /* bytes after the LLAP header */
#define LTU_ProbeSz (3 + LTU_ProbeLen)
#define LTU_CapUnicast 0x01
#define LTU_ProbeTimeout 5 /* seconds before the next probe */
#define LTU_NodeTimeout 10 /* seconds a node stays unicast without
							  receiving a unicast packet from it */

enum {
	kLTU_None,
	kLTU_Tentative, /* we wait for the answer to our probe */
	kLTU_Unicast
};

/*
	Cached state for a node that sends from a port other than 1954
*/
struct LTU_Node {
	ui5b ip; /* network byte order */
	ui4b port; /* network byte order */
	ui3b state;
	time_t received; /* its last unicast packet or answer */
	time_t probed; /* our last probe to it */
};
typedef struct LTU_Node LTU_Node;

/* Cache of peer nodes */
LOCALVAR LTU_Node LTU_Nodes[256];

#if use_winsock
LOCALVAR blnr have_winsock = falseblnr;
#endif

/* non-blocking I/O is good for the soul */
LOCALPROC set_nonblocking(my_SOCKET fd)
{
#if use_winsock
	int iResult;
	u_long iMode = 1;

	iResult = ioctlsocket(fd, FIONBIO, &iMode);
	if (iResult != NO_ERROR) {
		/*
			printf("ioctlsocket failed with error: %ld\n", iResult);
		*/
	}
#else
	fcntl(fd, F_SETFL, O_NONBLOCK);
#endif
}

LOCALPROC start_udp(void)
{
#if use_winsock
	WSADATA wsaData;
#endif
	struct sockaddr_in addr;
	struct ip_mreq mreq;
	int one = 1;

#if use_winsock
	if (0 != WSAStartup(MAKEWORD(2, 2), &wsaData)) {
#if UDP_dolog
		dbglog_writeln("WSAStartup fails");
#endif
		return;
	}
	have_winsock = trueblnr;
#endif

	if (my_INVALID_SOCKET == (sock_fd =
		socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP)))
	{
#if UDP_dolog
		dbglog_writeSockErr("socket");
#endif
		return;
	}

	if (0 != setsockopt(sock_fd, SOL_SOCKET, SO_REUSEADDR,
		(const void *)&one, sizeof(one)))
	{
#if UDP_dolog
		dbglog_writeSockErr("setsockopt SO_REUSEADDR");
#endif
		return;
	}

#if use_SO_REUSEPORT
	if (0 != setsockopt(sock_fd, SOL_SOCKET, SO_REUSEPORT,
		(const void *)&one, sizeof(one)))
	{
#if UDP_dolog
		dbglog_writeSockErr("setsockopt SO_REUSEPORT");
#endif
		return;
	}
	/*
		https://stackoverflow.com/questions/14388706/
		how-do-so-reuseaddr-and-so-reuseport-differ
			claims that SO_REUSEPORT is the same as SO_REUSEADDR for
			multicast addresses.
	*/
#endif

	/* bind it to any address it fancies */
	memset((char*)&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = INADDR_ANY;
	addr.sin_port = htons(1954);

	/* bind it */
#if ! use_winsock
	errno = 0;
#endif
	if (0 != bind(sock_fd, (struct sockaddr*)&addr, sizeof(addr))) {
#if UDP_dolog
		dbglog_writeSockErr("bind");
#endif
		return;
	}

	/* whack it on a multicast group */
	mreq.imr_multiaddr.s_addr = inet_addr("239.192.76.84");
	mreq.imr_interface.s_addr = INADDR_ANY;

	if (0 != setsockopt(sock_fd, IPPROTO_IP, IP_ADD_MEMBERSHIP,
		(const void *)&mreq, sizeof(mreq)))
	{
#if UDP_dolog
		dbglog_writeSockErr("setsockopt IP_ADD_MEMBERSHIP");
#endif
	}

	set_nonblocking(sock_fd);

	udp_ok = trueblnr;

	/* the unicast socket: any address, a port the system picks */
	if (my_INVALID_SOCKET == (uni_fd =
		socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP)))
	{
#if UDP_dolog
		dbglog_writeSockErr("socket uni_fd");
#endif
		return;
	}

	memset((char*)&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = INADDR_ANY;
	addr.sin_port = 0;

	if (0 != bind(uni_fd, (struct sockaddr*)&addr, sizeof(addr))) {
#if UDP_dolog
		dbglog_writeSockErr("bind uni_fd");
#endif
		return;
	}

	set_nonblocking(uni_fd);

	uni_ok = trueblnr;
}

LOCALVAR unsigned char *MyRxBuffer = NULL;
LOCALVAR struct sockaddr_in MyRxAddress;

/*
	External function needed at startup to initialize the LocalTalk
	functionality.
*/
LOCALFUNC blnr InitLocalTalk(void)
{
	LT_PickStampNodeHint();

	LT_TxBuffer = &tx_buffer[4];

	MyRxBuffer = malloc(rx_buffer_allocation);
	if (NULL == MyRxBuffer) {
		return falseblnr;
	}

	/* Set up UDP socket */
	start_udp();

	/* Initialized properly */
	return trueblnr;
}

LOCALPROC UnInitLocalTalk(void)
{
	if (my_INVALID_SOCKET != sock_fd) {
		if (0 != my_closesocket(sock_fd)) {
#if UDP_dolog
			dbglog_writeSockErr("my_closesocket sock_fd");
#endif
		}
	}

	if (my_INVALID_SOCKET != uni_fd) {
		if (0 != my_closesocket(uni_fd)) {
#if UDP_dolog
			dbglog_writeSockErr("my_closesocket uni_fd");
#endif
		}
	}

#if use_winsock
	if (have_winsock) {
		if (0 != WSACleanup()) {
#if UDP_dolog
			dbglog_writeSockErr("WSACleanup");
#endif
		}
	}
#endif

	if (NULL != MyRxBuffer) {
		free(MyRxBuffer);
	}
}

LOCALPROC putMyPID(ui3p p)
{
	/*
		puts my process ID in network byte order at p.
		we assume a pid is at most 32 bits.  As far as I know
		there's no actual implementation of POSIX with 64-bit PIDs so we
		should be ok.
	*/
	int i;

#if LT_MayHaveEcho
	ui5r v = LT_MyStamp;
#else
	ui5r v = (ui5r)getpid();
#endif

	for (i = 0; i < 4; i++) {
		p[i] = (v >> (3 - i)*8) & 0xff;
	}
}

LOCALPROC embedMyPID(void)
{
	/* embeds my process ID at the start of the Tx buffer */
	putMyPID(tx_buffer);
}

/*
	LTU_IsUnicast returns trueblnr if directed data for the node goes
	to it unicast
*/
LOCALFUNC blnr LTU_IsUnicast(LTU_Node *node, time_t now)
{
	return (kLTU_Unicast == node->state)
		&& (now - node->received < LTU_NodeTimeout);
}

/*
	LTU_SendTo sends n bytes at p to an address and port, in network
	byte order, from the unicast socket if there is one
*/
LOCALPROC LTU_SendTo(ui3p p, int n, ui5b ip, ui4b port)
{
	struct sockaddr_in dest;
	size_t bytes;

	memset((char*)&dest, 0, sizeof(dest));
	dest.sin_family = AF_INET;
	dest.sin_addr.s_addr = ip;
	dest.sin_port = port;

	bytes = sendto(uni_ok ? uni_fd : sock_fd,
		(const void *)p, n, 0,
		(struct sockaddr*)&dest, sizeof(dest));
#if UDP_dolog
	dbglog_writeCStr("sent ");
	dbglog_writeNum(bytes);
	dbglog_writeCStr(" bytes");
	dbglog_writeReturn();
#endif
	(void) bytes; /* avoid warning about unused */
}

/*
	LTU_SendProbe sends a probe (src 0) or the answer to one (dst 0),
	unicast
*/
LOCALPROC LTU_SendProbe(ui5b ip, ui4b port, ui3r dst, ui3r src)
{
	ui3b p[4 + LTU_ProbeSz];

	putMyPID(p);
	p[4] = dst;
	p[5] = src;
	p[6] = LTU_ProbeType;
	p[7] = 0; /* the length, big-endian */
	p[8] = LTU_ProbeLen;
	p[9] = 'L'; /* the signature, with its version last */
	p[10] = 'T';
	p[11] = 'U';
	p[12] = 0x01;
	p[13] = LTU_CapUnicast;
	LTU_SendTo(p, sizeof(p), ip, port);
}

/*
	LTU_HeardUnicast marks a node as accepting unicast at the address
	and port of the received packet
*/
LOCALPROC LTU_HeardUnicast(LTU_Node *node, time_t now)
{
	node->ip = MyRxAddress.sin_addr.s_addr;
	node->port = MyRxAddress.sin_port;
	node->state = kLTU_Unicast;
	node->received = now;
}

/*
	LTU_Receive learns what it can from the received LLAP packet,
	of n bytes at p, and returns trueblnr if the packet should
	not go to the emulated Mac.
*/
LOCALFUNC blnr LTU_Receive(ui3p p, int n, blnr unicast)
{
	ui3r dst = p[0];
	ui3r src = p[1];
	ui3r type = p[2];
	ui5b ip = MyRxAddress.sin_addr.s_addr;
	ui4b port = MyRxAddress.sin_port;
	time_t now = time(NULL);
	LTU_Node *node;

	/* Is it an invalid type 00 LLAP packet ? */
	if (LTU_ProbeType == type) {
		/* It looks like one of ours (probe or probe response) */
		if ((n >= LTU_ProbeSz) && (0 == memcmp(p + 5, "LTU\001", 4))) {
			if ((0 == src) && (0 != dst) && (0xFF != dst)) {
				/* a probe: send a response */
				LTU_SendProbe(ip, port, 0, dst);
			} else
			if ((0 == dst) && (0 != src) && (0xFF != src)
				&& (0 != (p[9] & LTU_CapUnicast)))
			{
				/* It's a response and it matches the cache entry:
				   mark the peer as unicast capable
				 */
				node = &LTU_Nodes[src];
				if ((kLTU_None != node->state)
					&& (node->ip == ip) && (node->port == port))
				{
					LTU_HeardUnicast(node, now);
				}
			}
		}
		/* The Mac doesn't need to see this */
		return trueblnr;
	}

	/* No valid source node, pass on to the Mac without looking up
	 * our peer cache
	 */
	if ((0 == src) || (0xFF == src)) {
		return falseblnr;
	}

	/* Get the cache entry for that peer and act accordingly */
	node = &LTU_Nodes[src];
	if (htons(LTU_Port) == port) {
		/* an old implementation holds the node now */
		node->state = kLTU_None;
	} else
	if (unicast) {
		/* It's a unicast, we have a friend */
		LTU_HeardUnicast(node, now);
	} else
	if (0x81 != type) { /* Don't look at ENQs */
		/*
		  	It's a new node, one at another address or port from what we
			remember, or one with no unicast for LTU_NodeTimeout: Start
			again, mark the node tentative and send a probe.
			An already tentative node gets another probe only the
			previous one is at least LTU_ProbeTimeout old.
		*/
		if ((kLTU_None == node->state)
			|| (node->ip != ip) || (node->port != port)
			|| ((kLTU_Unicast == node->state)
				&& ! LTU_IsUnicast(node, now)))
		{
			node->ip = ip;
			node->port = port;
			node->state = kLTU_Tentative;
		} else
		if ((kLTU_Unicast == node->state)
			|| (now - node->probed < LTU_ProbeTimeout))
		{
			return falseblnr;
		}
		node->probed = now;
		LTU_SendProbe(ip, port, src, 0);
	}

	return falseblnr;
}

GLOBALOSGLUPROC LT_TransmitPacket(void)
{
	/* Write the packet to UDP */
#if UDP_dolog
	dbglog_writeln("writing to udp");
#endif
	embedMyPID();
	if (udp_ok) {
		ui3r dst = LT_TxBuffer[0];
		ui3r type = LT_TxBuffer[2];
		LTU_Node *node = &LTU_Nodes[dst];

		/* directed data goes unicast to a node that accepts it */
		if (((1 == type) || (2 == type)) && (0xFF != dst)
			&& LTU_IsUnicast(node, time(NULL)))
		{
			LTU_SendTo(tx_buffer, LT_TxBuffSz + 4,
				node->ip, node->port);
		} else {
			LTU_SendTo(tx_buffer, LT_TxBuffSz + 4,
				inet_addr("239.192.76.84"), htons(LTU_Port));
		}
	}
}

/*
	pidInPacketIsMine returns 1 if the process ID embedded in the packet
	is the same as the process ID of the current process
*/
LOCALFUNC int pidInPacketIsMine(void)
{
	/* is the PID in the packet my own PID? */
	int i;
	ui5r v;

#if LT_MayHaveEcho
	v = LT_MyStamp;
#else
	v = (ui5r)getpid();
#endif

	for (i = 0; i < 4; i++) {
		if (MyRxBuffer[i] != ((v >> (3 - i)*8) & 0xff)) {
			return 0;
		}
	}

	return 1;
}

/*
	ipInPacketIsMine returns 1 if the source IP for the just-received
	UDP packet is an IP address that is attached to an interface on this
	machine.
*/
#if ! LT_MayHaveEcho
LOCALFUNC int ipInPacketIsMine(void)
{
	if (MyRxAddress.sin_family != AF_INET) {
#if UDP_dolog
		dbglog_writeln(
			"baffling error: got a non-inet packet on an inet socket");
#endif
		return 1;
			/*
				because we should drop this garbled packet on the floor
			*/
	}
	in_addr_t raddr = MyRxAddress.sin_addr.s_addr;

	/*
		Now we need to iterate through all the interfaces on the machine
	*/
	struct ifaddrs *iflist, *ifptr;
	struct sockaddr_in *addr;

	int foundAddress = 0;

	getifaddrs(&iflist);
	for (ifptr = iflist; ifptr; ifptr = ifptr->ifa_next) {
		/* if there is no address in this slot, skip it and move on */
		if (! ifptr->ifa_addr) {
			continue;
		}

		/* if it's not an af_inet then we skip it */
		if (ifptr->ifa_addr->sa_family != AF_INET) {
			continue;
		}

		addr = (struct sockaddr_in*)ifptr->ifa_addr;

		if (addr->sin_addr.s_addr == raddr) {
			foundAddress = 1;
		}
	}
	freeifaddrs(iflist);

	return foundAddress;
}
#endif

/*
	packetIsOneISent returns 1 if this looks like a packet that this
	process sent and 0 if it looks like a packet that a different
	process sent.  This provides loopback protection so that we do not
	try to consume packets that we sent ourselves.  We do this by
	checking the process ID embedded in the packet and the IP address
	the packet was sent from.  It would be neater to just look at the
	LocalTalk node ID embedded in the LLAP packet, but this doesn't
	actually work, because during address acquisition it is entirely
	legitimate (and, in the case of collision, *required*) for another
	node to send a packet from what we think is our own node ID.
*/
#if ! LT_MayHaveEcho
LOCALFUNC int packetIsOneISent(void)
{
	/*
		do the PID comparison first because it's faster and most of the
		time will disambiguate for us
	*/
	if (pidInPacketIsMine()) {
		return ipInPacketIsMine();
	}
	return 0;
}
#endif

LOCALFUNC int GetNextPacket(my_SOCKET fd)
{
	unsigned char* device_buffer = MyRxBuffer;
	socklen_t addrlen = sizeof(MyRxAddress);

#if ! use_winsock
	errno = 0;
#endif
	int bytes = recvfrom(fd, (void *)device_buffer,
		rx_buffer_allocation, 0,
		(struct sockaddr*)&MyRxAddress, &addrlen);
	if (bytes < 0) {
#if use_winsock
		if (WSAEWOULDBLOCK != WSAGetLastError())
#else
		if (EAGAIN != errno)
#endif
		{
#if UDP_dolog
			dbglog_writeCStr("ret");
			dbglog_writeNum(bytes);
			dbglog_writeCStr(", bufsize ");
			dbglog_writeNum(rx_buffer_allocation);
#if ! use_winsock
			dbglog_writeCStr(", errno = ");
			dbglog_writeCStr(strerror(errno));
#endif
			dbglog_writeReturn();
#endif
		}
	} else {
#if UDP_dolog
		dbglog_writeCStr("got ");
		dbglog_writeNum(bytes);
		dbglog_writeCStr(", bufsize ");
		dbglog_writeNum(rx_buffer_allocation);
		dbglog_writeReturn();
#endif
	}
	return bytes;
}

GLOBALOSGLUPROC LT_ReceivePacket(void)
{
	blnr unicast;
	int bytes;

label_retry:
	unicast = falseblnr;
	bytes = GetNextPacket(sock_fd);
	if ((bytes <= 0) && uni_ok) {
		unicast = trueblnr;
		bytes = GetNextPacket(uni_fd);
	}
	if (bytes > 0) {
#if LT_MayHaveEcho
		CertainlyNotMyPacket = ! pidInPacketIsMine();
#endif

#if ! LT_MayHaveEcho
		if (packetIsOneISent()) {
			goto label_retry;
		}
#endif

		if ((bytes >= 4 + 3) && ! pidInPacketIsMine()
			&& LTU_Receive(MyRxBuffer + 4, bytes - 4, unicast))
		{
			goto label_retry;
		}

		{
#if UDP_dolog
			dbglog_writeCStr("passing ");
			dbglog_writeNum(bytes - 4);
			dbglog_writeCStr(" bytes to receiver");
			dbglog_writeReturn();
#endif
			LT_RxBuffer = MyRxBuffer + 4;
			LT_RxBuffSz = bytes - 4;
		}
	}
}
