/**
 *    Name:        lan_test.c
 *    Description: the library's test: three devices in one program over 127.0.0.1 (a host, one that finds its room by
 *                 its beacon, one that joins it by its address, with two players), a game of its own, a tenth of the
 *                 datagrams lost; a room found with no beacon heard, by a SEEK; and a room with a code
 *    Version:     0.3.1
 *    Created:     06-11-2026
 *    Modified:    19-12-2026
 *    Author:      Sebastian Toyos
 *
 *    license:BSD-3-Clause
 *    The game: a number every device steps with every slot's inputs at each frame. Checked: the rooms (the beacon,
 *    JOIN by it and by the address, the list, the slots), the host's FREE PLAY in its room's beacon and its game's
 *    START (none where it set none), the same frames on every device, the frames held while a
 *    device is not heard and for whom, a device gone after 3 seconds (the others go on without it), a device out of
 *    step (its hash), the host gone.
 *
 *    The rooms found where no broadcast is heard: a host whose beacons go to a port the devices looking for rooms do
 *    not listen at (what a device hears of them where the system refuses broadcasts), found by the device whose SEEK
 *    it hears and not by the one that seeks at another port; and the addresses a sweep goes to (lan_udp.h's).
 *
 *    A room with a code (issue 33 of outrunners-port): its beacon says so, a device joins it with the code alone, and
 *    a datagram with no tag (a LEAVE written by hand for one of its devices) is dropped, where an open room hears it;
 *    JOINs under one of its devices' names with a wrong code count against the host's limit like any device's.
 */
#include "arcade_lan.h"
#include "../src/lan_udp.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define DEVICES             3
#define HISTORY             8192       /* each device's numbers, by frame */
#define BEACON_PORT         27731      /* (its seeks' port the next, the library's choice) */
#define FAR_BEACON_PORT     27733      /* the room found by a SEEK: its beacons' port, */
#define DEAF_BEACON_PORT    27734      /* the one the device that looks for it listens at, */
#define SEEK_PORT           27735      /* its seeks' port; */
#define OTHER_BEACON_PORT   27736      /* another device's, */
#define NOBODYS_SEEK_PORT   27738      /* and the one it seeks at, where no host listens */
#define CODED_BEACON_PORT   27740      /* the room with a code (its seeks' 27741), */
#define OPEN_BEACON_PORT    27742      /* and the open one beside it (27743) */
#define INPUT_BYTES         2

typedef struct
{
	const char *name;
	int players;
	lan_device *lan;
	bool started;
	int first_slot;
	uint64_t number;
	uint32_t run;              /* the frames it ran */
	uint64_t history[HISTORY];
	uint32_t random;
	bool off;                  /* not ticked: unheard */
	bool wrong;                /* its hashes wrong from now on */
} device;

static device devices[DEVICES] = { { "HOST", 1 }, { "Searcher", 1 }, { "two-player", 2 } };
static int failures;

static void check(bool ok, const char *what)
{
	printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok)
		failures++;
}

static uint64_t step_game(uint64_t number, uint32_t frame, const uint8_t *inputs)
{
	for (int at = 0; at < LAN_PLAYERS * INPUT_BYTES; at++)
		number = (number ^ inputs[at]) * 0x100000001b3ull + (uint64_t)at;
	return number ^ frame;
}

static void tick(device *each)
{
	uint8_t settings[LAN_SETTINGS_MOST];
	size_t size;

	if (each->off)
		return;
	lan_update(each->lan);
	if (lan_game_started(each->lan, settings, &size, &each->first_slot))
	{
		each->started = true;
		each->number = size;
		for (size_t at = 0; at < size; at++)
			each->number = (each->number ^ settings[at]) * 0x100000001b3ull;
		each->run = 0;
	}
	if (lan_role_of(each->lan) != LAN_PLAYING)
		return;
	{
		uint8_t own[LAN_PLAYERS * INPUT_BYTES], all[LAN_PLAYERS * INPUT_BYTES];

		for (int at = 0; at < each->players * INPUT_BYTES; at++)
		{
			each->random = each->random * 1664525u + 1013904223u;
			own[at] = (uint8_t)(each->random >> 24);
		}
		lan_give_inputs(each->lan, own);
		if (lan_next_frame(each->lan, all))
		{
			const uint32_t frame = lan_frame_number(each->lan) - 1u;

			each->number = step_game(each->number, frame, all);
			each->history[frame % HISTORY] = each->number;
			each->run = frame + 1u;
			lan_frame_hash(each->lan, frame, each->number ^ (each->wrong ? 1u : 0u));
		}
	}
}

static void tick_all(int ticks)
{
	for (int count = 0; count < ticks; count++)
		for (int index = 0; index < DEVICES; index++)
			tick(&devices[index]);
}

static uint32_t least_run(void)
{
	uint32_t least = UINT32_MAX;

	for (int index = 0; index < DEVICES; index++)
		if (!devices[index].off && devices[index].run < least)
			least = devices[index].run;
	return least;
}

/* The devices ticked agree on every frame of the last 'frames' they all ran */
static bool same_frames(uint32_t frames)
{
	const uint32_t last = least_run();

	for (uint32_t frame = last > frames ? last - frames : 0; frame < last; frame++)
		for (int index = 1; index < DEVICES; index++)
			if (!devices[index].off && !devices[0].off
				&& devices[index].history[frame % HISTORY] != devices[0].history[frame % HISTORY])
			{
				printf("      frame %" PRIu32 ": %s %016" PRIx64 ", %s %016" PRIx64 "\n", frame, devices[0].name,
					devices[0].history[frame % HISTORY], devices[index].name, devices[index].history[frame % HISTORY]);
				return false;
			}
	return true;
}

/* A room found with no beacon heard, by a SEEK, and the addresses a sweep goes to */
static void rooms_by_seek(void)
{
	const lan_config hosting = { { 'T', 'E', 'S', 'T' }, 1, FAR_BEACON_PORT, INPUT_BYTES, 3, 10, LAN_LOCKSTEP,
		SEEK_PORT };
	const lan_config seeking = { { 'T', 'E', 'S', 'T' }, 1, DEAF_BEACON_PORT, INPUT_BYTES, 3, 10, LAN_LOCKSTEP,
		SEEK_PORT };
	const lan_config apart = { { 'T', 'E', 'S', 'T' }, 1, OTHER_BEACON_PORT, INPUT_BYTES, 3, 10, LAN_LOCKSTEP,
		NOBODYS_SEEK_PORT };
	lan_device *host = lan_open(&hosting, "Far host", 1), *seeker = lan_open(&seeking, "Seeker", 1);
	lan_device *other = lan_open(&apart, "Other", 1);
	lan_room rooms[LAN_ROOMS], none[LAN_ROOMS];
	lan_member members[LAN_DEVICES];
	uint32_t first = 0, last = 0;
	int found = 0, others = 0, ticks;

	if (!host || !seeker || !other)
	{
		check(false, "the devices of the room found by a SEEK");
		return;
	}
	check(lan_host(host), "a host whose beacons the others do not hear");
	lan_search(seeker);
	lan_search(other);
	for (ticks = 0; ticks < 600; ticks++)
	{
		lan_update(host);
		lan_update(seeker);
		lan_update(other);
		if (!found)
			found = lan_rooms(seeker, rooms);
		others += lan_rooms(other, none);
	}
	check(found == 1 && strcmp(rooms[0].name, "FAR HOST") == 0, "its room found by a SEEK, no beacon heard");
	check(found == 1 && rooms[0].host.ip == 0x7F000001u && rooms[0].host.port == lan_port(host) && !rooms[0].playing,
		"the room's host where its answer came from: its own socket");
	check(lan_rooms(seeker, rooms) == 1, "the room kept while its host answers");
	check(found == 1 && !rooms[0].free_play, "no FREE PLAY in a room whose host set none");
	check(others == 0, "and no room for the device that seeks where no host listens");
	if (found)
		lan_join(seeker, &rooms[0]);
	for (ticks = 0; ticks < 400 && (lan_role_of(seeker) != LAN_IN_ROOM || lan_members(host, members) != 2); ticks++)
	{
		lan_update(host);
		lan_update(seeker);
	}
	check(lan_role_of(seeker) == LAN_IN_ROOM && lan_members(host, members) == 2, "JOIN, the room found so");
	lan_close(other);
	lan_close(seeker);
	lan_close(host);

	/* a sweep's addresses: 192.168.1.42/24, 10.1.2.42/8, 172.31.0.5/30, and those it has none for */
	check(lan_udp_sweep_range(0xC0A8012Au, 0xFFFFFF00u, &first, &last) && first == 0xC0A80101u && last == 0xC0A801FEu,
		"a sweep: a /24's addresses, but the network's own and its broadcast's");
	check(lan_udp_sweep_range(0x0A01022Au, 0xFF000000u, &first, &last) && first == 0x0A010201u && last == 0x0A0102FEu,
		"of a larger network, the /24 around the device");
	check(lan_udp_sweep_range(0xAC1F0005u, 0xFFFFFFFCu, &first, &last) && first == 0xAC1F0005u && last == 0xAC1F0006u,
		"of a smaller one, its own");
	check(!lan_udp_sweep_range(0x08080808u, 0xFFFFFF00u, &first, &last)
		&& !lan_udp_sweep_range(0xAC200001u, 0xFFFFFF00u, &first, &last)
		&& !lan_udp_sweep_range(0xA9FE0001u, 0xFFFF0000u, &first, &last)
		&& !lan_udp_sweep_range(0xC0A80101u, 0xFFFFFFFFu, &first, &last),
		"none of a network that is not private, nor of an address alone");
	check(lan_udp_local(0x7F000001u) && lan_udp_local(0xC0A80105u) && lan_udp_local(0x0A000001u)
		&& lan_udp_local(0xAC100001u) && !lan_udp_local(0x08080808u) && !lan_udp_local(0xAC200001u)
		&& !lan_udp_local(0xFFFFFFFFu), "a SEEK answered to this device's address or a private network's alone");
}

/* A datagram written by hand, as a device that overheard the room would send it: of 'kind', from 'sender', of 'room',
   its header alone and 'tail' bytes of zeros (a tag, wrong) */
static void forge(lan_socket socket, uint16_t to_port, int kind, uint32_t sender, uint32_t room, size_t tail)
{
	uint8_t packet[15 + 8];
	const lan_address to = { LAN_LOOPBACK, to_port };

	memset(packet, 0, sizeof(packet));
	packet[0] = 'T';
	packet[1] = 'E';
	packet[2] = 'S';
	packet[3] = 'T';
	packet[4] = 3;
	packet[5] = 1;
	packet[6] = (uint8_t)kind;
	packet[7] = (uint8_t)(sender & 0xFF);
	packet[8] = (uint8_t)((sender >> 8) & 0xFF);
	packet[9] = (uint8_t)((sender >> 16) & 0xFF);
	packet[10] = (uint8_t)((sender >> 24) & 0xFF);
	packet[11] = (uint8_t)(room & 0xFF);
	packet[12] = (uint8_t)((room >> 8) & 0xFF);
	packet[13] = (uint8_t)((room >> 16) & 0xFF);
	packet[14] = (uint8_t)((room >> 24) & 0xFF);
	lan_udp_send(socket, to, packet, 15 + (tail < 8 ? tail : 8));
}

/* A LEAVE with no tag */
static void forge_leave(lan_socket socket, uint16_t to_port, uint32_t sender, uint32_t room)
{
	forge(socket, to_port, 4, sender, room, 0);
}

/* A room with a code: found as one, joined with its code alone (WRONG CODE without it, or with another), its game
   played; a LEAVE with no tag dropped in it, and the same LEAVE heard in an open room */
static void coded_rooms(void)
{
	const lan_config coded_config = { { 'T', 'E', 'S', 'T' }, 1, CODED_BEACON_PORT, INPUT_BYTES, 3, 0, LAN_LOCKSTEP };
	const lan_config open_config = { { 'T', 'E', 'S', 'T' }, 1, OPEN_BEACON_PORT, INPUT_BYTES, 3, 0, LAN_LOCKSTEP };
	lan_device *host = lan_open(&coded_config, "Coded", 1);
	lan_device *finder = lan_open(&coded_config, "Finder", 1);
	lan_device *wrong = lan_open(&coded_config, "Wrong", 1);
	lan_device *none = lan_open(&coded_config, "None", 1);
	lan_room rooms[LAN_ROOMS], wrong_rooms[LAN_ROOMS], none_rooms[LAN_ROOMS];
	lan_member members[LAN_DEVICES];
	char code[LAN_CODE_LENGTH + 1], lower[LAN_CODE_LENGTH + 1], wrong_code[LAN_CODE_LENGTH + 1];
	lan_socket socket;
	int found = 0, ticks, count, least;
	const char *problem;

	if (!host || !finder || !wrong || !none)
	{
		check(false, "the devices of the coded room");
		return;
	}

	check(lan_host_coded(host), "a host with a code");
	check(lan_code(host, code), "the host's code");
	{
		bool letters = strlen(code) == LAN_CODE_LENGTH;
		for (int at = 0; letters && at < LAN_CODE_LENGTH; at++)
			letters = strchr(LAN_CODE_LETTERS, code[at]) != NULL;
		check(letters, "the code's letters, from LAN_CODE_LETTERS");
	}

	lan_search(finder);
	lan_search(wrong);
	lan_search(none);
	for (ticks = 0; ticks < 400 && !found; ticks++)
	{
		lan_update(host);
		lan_update(finder);
		lan_update(wrong);
		lan_update(none);
		found = lan_rooms(finder, rooms);
		lan_rooms(wrong, wrong_rooms);
		lan_rooms(none, none_rooms);
	}
	check(found == 1 && rooms[0].coded, "the room found, it says coded");

	{
		const int letters = (int)strlen(LAN_CODE_LETTERS);
		const int next = ((int)(strchr(LAN_CODE_LETTERS, code[0]) - LAN_CODE_LETTERS) + 1) % letters;

		wrong_code[0] = LAN_CODE_LETTERS[next];
		memcpy(wrong_code + 1, code + 1, LAN_CODE_LENGTH - 1);
		wrong_code[LAN_CODE_LENGTH] = '\0';
	}
	lan_join_coded(wrong, &rooms[0], wrong_code);
	for (ticks = 0; ticks < 400 && (problem = lan_problem(wrong)) == NULL; ticks++)
	{
		lan_update(host);
		lan_update(finder);
		lan_update(wrong);
		lan_update(none);
	}
	check(problem && strcmp(problem, "WRONG CODE") == 0, "a wrong code: WRONG CODE");
	check(lan_role_of(wrong) == LAN_OFF, "and the device out of the room");

	lan_join(none, &rooms[0]);
	for (ticks = 0; ticks < 400 && (problem = lan_problem(none)) == NULL; ticks++)
	{
		lan_update(host);
		lan_update(finder);
		lan_update(wrong);
		lan_update(none);
	}
	check(problem && strcmp(problem, "WRONG CODE") == 0, "no code to a coded room: WRONG CODE");
	check(lan_role_of(none) == LAN_OFF, "and the device out of the room");

	for (int at = 0; at < LAN_CODE_LENGTH; at++)
		lower[at] = (char)(code[at] >= 'A' && code[at] <= 'Z' ? code[at] + 32 : code[at]);
	lower[LAN_CODE_LENGTH] = '\0';
	lan_join_coded(finder, &rooms[0], lower);
	for (ticks = 0; ticks < 400 && (lan_role_of(finder) != LAN_IN_ROOM
		|| lan_members(host, members) != 2); ticks++)
	{
		lan_update(host);
		lan_update(finder);
		lan_update(wrong);
		lan_update(none);
	}
	check(lan_role_of(finder) == LAN_IN_ROOM && lan_members(host, members) == 2,
		"JOIN with the code in lower case");
	check(lan_code(finder, lower) && strcmp(lower, code) == 0, "the code of the device that joined, the host's");

	socket = lan_udp_open(0, false);
	for (int copy = 0; copy < 3; copy++)
		forge_leave(socket, lan_port(host), members[1].id, members[0].id);
	least = 2;
	for (ticks = 0; ticks < 100; ticks++)
	{
		lan_update(host);
		lan_update(finder);
		count = lan_members(host, members);
		least = count < least ? count : least;
	}
	check(least == 2, "a LEAVE with no tag, in a coded room: dropped");

	/* JOINs under the name of the device in the room, with a wrong tag: wrong codes like any device's, 8 answered in
	   the second and the rest not checked (a device's of the room would otherwise try the codes at the host's speed) */
	{
		uint8_t answer[64];
		lan_address from;
		size_t size;
		int refused = 0;

		while (lan_udp_receive(socket, answer, sizeof(answer), &from) > 0)
			;
		for (int copy = 0; copy < 20; copy++)
			forge(socket, lan_port(host), 2, members[1].id, members[0].id, 8);
		for (ticks = 0; ticks < 10; ticks++)
		{
			lan_update(host);
			lan_update(finder);
			while ((size = lan_udp_receive(socket, answer, sizeof(answer), &from)) > 0)
				refused += size > 6 && answer[6] == 5;
		}
		check(refused == 8, "wrong JOINs under a room's device's name: 8 refused in the second, the rest not checked");
		check(lan_members(host, members) == 2 && lan_role_of(finder) == LAN_IN_ROOM, "and the device in the room still");
	}

	/* a game in the coded room: its START, INPUTs and FRAMES tagged */
	check(lan_start(host, "CODED", 5), "the coded room's START");
	{
		lan_device *const players[2] = { host, finder };
		uint32_t frames[2] = { 0, 0 };

		for (ticks = 0; ticks < 300; ticks++)
			for (int index = 0; index < 2; index++)
			{
				uint8_t own[LAN_PLAYERS * INPUT_BYTES] = { 0 }, all[LAN_PLAYERS * INPUT_BYTES];

				lan_update(players[index]);
				lan_game_started(players[index], NULL, NULL, NULL);
				if (lan_role_of(players[index]) != LAN_PLAYING)
					continue;
				own[0] = (uint8_t)ticks;
				lan_give_inputs(players[index], own);
				if (lan_next_frame(players[index], all))
					frames[index]++;
			}
		check(frames[0] > 250 && frames[1] > 250, "its game run on both devices");
	}

	{
		lan_device *open_host = lan_open(&open_config, "Open", 1);
		lan_device *joiner = lan_open(&open_config, "Joiner", 1);
		const lan_address by_address = { LAN_LOOPBACK, lan_port(open_host) };
		const lan_room by_addr_room = lan_room_at(by_address);

		if (!open_host || !joiner)
		{
			check(false, "the devices of the open room");
			lan_udp_close(socket);
			lan_close(host);
			lan_close(finder);
			lan_close(wrong);
			lan_close(none);
			return;
		}
		lan_host(open_host);
		lan_join(joiner, &by_addr_room);
		for (ticks = 0; ticks < 400 && lan_members(open_host, members) != 2; ticks++)
		{
			lan_update(open_host);
			lan_update(joiner);
		}
		check(lan_members(open_host, members) == 2, "the open room, its two devices");

		for (int copy = 0; copy < 3; copy++)
			forge_leave(socket, lan_port(open_host), members[1].id, members[0].id);
		least = 2;
		for (ticks = 0; ticks < 100; ticks++)
		{
			lan_update(open_host);
			count = lan_members(open_host, members);
			least = count < least ? count : least;
			lan_update(joiner);
		}
		check(least == 1, "the same LEAVE in an open room: the device gone (until it asks again)");

		lan_close(joiner);
		lan_close(open_host);
	}

	lan_udp_close(socket);
	lan_close(host);
	lan_close(finder);
	lan_close(wrong);
	lan_close(none);
}

int main(void)
{
	lan_config config = { { 'T', 'E', 'S', 'T' }, 1, BEACON_PORT, INPUT_BYTES, 3, 10 };
	device *host = &devices[0], *searcher = &devices[1], *pair = &devices[2];
	lan_member members[LAN_DEVICES];
	lan_room rooms[LAN_ROOMS];
	const char *problem;
	char name[LAN_NAME_LENGTH + 1];
	int found = 0, count, ticks;
	uint32_t before;
	bool waited = false;

	for (int index = 0; index < DEVICES; index++)
	{
		devices[index].lan = lan_open(&config, devices[index].name, devices[index].players);
		devices[index].random = 0x9E3779B9u * (uint32_t)(index + 1);
		if (!devices[index].lan)
		{
			printf("FAIL  no network for %s\n", devices[index].name);
			return 1;
		}
	}

	/* the rooms */
	lan_set_free_play(host->lan, true);
	check(lan_host(host->lan), "the host's room");
	lan_search(searcher->lan);
	{
		const lan_address address = { 0x7F000001u, lan_port(host->lan) };
		const lan_room by_address = lan_room_at(address);

		check(lan_join(pair->lan, &by_address), "JOIN by the host's address");
	}
	for (ticks = 0; ticks < 200 && !found; ticks++)
	{
		tick_all(1);
		found = lan_rooms(searcher->lan, rooms);
	}
	check(found == 1 && strcmp(rooms[0].name, "HOST") == 0, "the room found, its host's name");
	check(found == 1 && rooms[0].free_play, "the room's FREE PLAY in its beacon");
	if (found)
		lan_join(searcher->lan, &rooms[0]);
	for (ticks = 0; ticks < 400 && (lan_role_of(searcher->lan) != LAN_IN_ROOM || lan_role_of(pair->lan) != LAN_IN_ROOM
		|| lan_members(host->lan, members) != 3); ticks++)
		tick_all(1);
	tick_all(40);    /* (the list sent again to both) */
	count = lan_members(pair->lan, members);
	check(count == 3 && members[0].own == false && strcmp(members[0].name, "HOST") == 0, "the list at a device: the host first");
	check(lan_members(host->lan, members) == 3, "the host's list: three devices");
	printf("      the list:");
	for (int index = 0; index < count; index++)
		printf(" %s (%d player%s, slot %d)", members[index].name, members[index].players,
			members[index].players > 1 ? "s" : "", members[index].first_slot + 1);
	printf("\n");
	check(strcmp(members[2].name, "TWO-PLAYER") == 0 || strcmp(members[1].name, "TWO-PLAYER") == 0,
		"names kept as the library writes them (upper case)");

	/* the game */
	check(lan_start(host->lan, "SETTINGS", 8), "the host's START");
	tick_all(1500);
	check(host->started && searcher->started && pair->started, "the game started on every device");
	check(lan_free_play(host->lan) && lan_free_play(searcher->lan) && lan_free_play(pair->lan),
		"the game's FREE PLAY on every device, from its START");
	check(host->first_slot == 0 && ((pair->first_slot == 1 && searcher->first_slot == 3)
		|| (searcher->first_slot == 1 && pair->first_slot == 2)), "the slots: the host's first, then in the list's order");
	check(least_run() > 1400, "frames run with a tenth of the datagrams lost");
	printf("      frames run: %" PRIu32 " %" PRIu32 " %" PRIu32 " in 1500\n", host->run, searcher->run, pair->run);
	check(same_frames(1400), "every device the same frames");

	/* a device unheard for 2 seconds: the others hold, waiting for it, then go on with it */
	pair->off = true;
	before = least_run();
	for (ticks = 0; ticks < 120; ticks++)
	{
		tick_all(1);
		waited = waited || (lan_waiting(host->lan, name) && strcmp(name, "TWO-PLAYER") == 0);
	}
	check(host->run - before <= (uint32_t)config.delay + 2u && searcher->run - before <= (uint32_t)config.delay + 2u,
		"the frames held while a device is unheard");
	check(waited, "and the host says for whom");
	pair->off = false;
	tick_all(600);
	check(least_run() > before + 400, "the game going on when it is heard again");
	check(same_frames(500), "every device the same frames again");

	/* a device gone: after 3 seconds the others go on without it */
	pair->off = true;
	before = host->run;
	tick_all(800);
	check(host->run > before + 400 && searcher->run > before + 400, "the game going on without a device gone");
	check(same_frames(400), "the two left the same frames");
	count = lan_members(searcher->lan, members);
	check(count == 3 && members[pair->first_slot == 1 ? 1 : 2].gone, "the device gone, in the list");

	/* out of step */
	searcher->wrong = true;
	for (ticks = 0, problem = NULL; ticks < 200 && !problem; ticks++)
	{
		tick_all(1);
		problem = lan_problem(host->lan);
	}
	check(problem && strcmp(problem, "OUT OF STEP") == 0, "a device's hash that differs: OUT OF STEP at the host");
	for (ticks = 0, problem = NULL; ticks < 200 && !problem; ticks++)
	{
		tick_all(1);
		problem = lan_problem(searcher->lan);
	}
	check(problem && strcmp(problem, "OUT OF STEP") == 0, "and at the device");

	/* the host gone */
	lan_leave(host->lan);
	for (ticks = 0, problem = NULL; ticks < 300 && !problem; ticks++)
	{
		tick_all(1);
		problem = lan_problem(searcher->lan);
	}
	check(problem && strcmp(problem, "HOST GONE") == 0 && lan_role_of(searcher->lan) == LAN_OFF, "the host gone: HOST GONE");

	for (int index = 0; index < DEVICES; index++)
		lan_close(devices[index].lan);

	rooms_by_seek();
	coded_rooms();
	printf(failures ? "%d failed\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
