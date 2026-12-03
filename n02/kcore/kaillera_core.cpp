
#include "kaillera_core.h"
#include "k_message.h"
#include "../common/k_framecache.h"
#include <cstdio>
#ifdef _WIN32
#include "../errr.h"
#else
#include <chrono>

#define n02_TRACE() ((void)0)

static unsigned int GetTickCount()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
#endif

#define KAILLERA_CONNECTION_RESP_MAX_DELAY 15000
#define KAILLERA_LOGIN_RESP_MAX_DELAY 10000
#define KAILLERA_GAME_LOSTCON_TIMEOUT 10000
#define KAILLERA_TIMEOUT_RESET 60000
#define KAILLERA_TIMEOUT_NETSYNC 120000
#define KAILLERA_TIMEOUT_NETSYNC_RETR_INTERVAL 5000

extern int PACKETLOSSCOUNT;

typedef struct {
	k_message * connection;
	int frameno;
	int dframeno;
	int throughput;
	int pps;
	int REQDATALEN;
	int DATALEN;
	k_framecache USERDATA;
	oslist<char*, 256> kaillera_incoming_data_cache;
	oslist<char*, 256> kaillera_gv_queue;
	int playerno;
	int PORT;
	char IP[128];
	char APP[128];
	char GAME[128];
	char USERNAME[32];
	char conset;
	int USERSTAT; //0 = dc; 1 = connected; 2 = logged in; 3 = in game
	int PLAYERSTAT; //0 = idle; 1 = netsync; 2 = playing
	bool owner;
	bool game_id_requested;
	unsigned int game_id;
	bool user_id_requested;
	bool leave_game_requested;
	unsigned short user_id;
	unsigned int tmoutrsttime;
} KAILLERAC_;

KAILLERAC_ KAILLERAC;




void kaillera_print_core_status(){
	kaillera_core_debug("USS/PS: %i/%i", KAILLERAC.USERSTAT, KAILLERAC.PLAYERSTAT);
	kaillera_core_debug("ICACHE: %i - %i", KAILLERAC.kaillera_incoming_data_cache.length, KAILLERAC.kaillera_gv_queue.length);
}

//void __cdecl kprintf(char * arg_0, ...);

bool kaillera_core_initialized = false;

#ifdef _WIN32
void p2p_InitializeTime();
int p2p_GetTime();
#else
static unsigned int p2p_GetTime() { return GetTickCount(); }
#endif


bool kaillera_logged_in(){
	return KAILLERAC.USERSTAT >= 2;
}

bool kaillera_is_connected(){
	return KAILLERAC.USERSTAT > 0;
}
int kaillera_get_frames_count(){
	return KAILLERAC.frameno;
}
int kaillera_get_delay(){
	return KAILLERAC.dframeno;
}

bool kaillera_core_cleanup(){
	//kprintf(__FILE__ ":%i", __LINE__);
	n02_TRACE();
	if (kaillera_core_initialized){
		if (KAILLERAC.connection)
			delete KAILLERAC.connection;
		KAILLERAC.connection = 0;
		KAILLERAC.USERSTAT = 0;
		KAILLERAC.PLAYERSTAT = -1;

		while (KAILLERAC.kaillera_incoming_data_cache.length>0) {
			free(KAILLERAC.kaillera_incoming_data_cache[0]);
			KAILLERAC.kaillera_incoming_data_cache.removei(0);
		}
		
		while (KAILLERAC.kaillera_gv_queue.length>0) {
			free(KAILLERAC.kaillera_gv_queue[0]);
			KAILLERAC.kaillera_gv_queue.removei(0);
		}

		kaillera_core_initialized = false;

	} return true;
}

bool kaillera_disconnect(char * quitmsg){
	n02_TRACE();
	if (KAILLERAC.USERSTAT >= 1) {
		if (KAILLERAC.USERSTAT > 1) {
			k_instruction ls;
			ls.type = USERLEAV;
			ls.store_short(-1);
			ls.store_string(quitmsg);
			KAILLERAC.connection->send_instruction(&ls);
			KAILLERAC.USERSTAT = 0;
			KAILLERAC.PLAYERSTAT = -1;
			return true;
		}
	} else {
		KAILLERAC.USERSTAT = 0;
		KAILLERAC.PLAYERSTAT = -1;
		return true;
	}
	return true;
}


bool kaillera_core_initialize(int port, char * appname, char * username, char connection_setting){
	#ifdef _WIN32
	p2p_InitializeTime();
	#endif
	if (connection_setting < 1 || connection_setting > 6)
		return false;
	
	if (kaillera_core_initialized) kaillera_core_cleanup();
	
	KAILLERAC.PORT = port;
	KAILLERAC.conset = connection_setting;
	
	snprintf(KAILLERAC.APP, sizeof(KAILLERAC.APP), "%s", appname);
	snprintf(KAILLERAC.USERNAME, sizeof(KAILLERAC.USERNAME), "%s", username);
	
	KAILLERAC.connection = new k_message;
	if (!KAILLERAC.connection->initialize(KAILLERAC.PORT)){
		delete KAILLERAC.connection;
		KAILLERAC.connection = nullptr;
		return false;
	}
	KAILLERAC.PORT = KAILLERAC.connection->get_port();

	KAILLERAC.kaillera_incoming_data_cache.clear();
	KAILLERAC.kaillera_gv_queue.clear();

	kaillera_core_initialized = true;

	return true;
}

int kaillera_core_get_port(){
	return KAILLERAC.PORT;
}

bool kaillera_core_connect(char * ip, int port){
	
	kaillera_core_debug("Connecting to %s:%i", ip, port);
	
	snprintf(KAILLERAC.IP, sizeof(KAILLERAC.IP), "%s", ip);
	
	k_socket ksock;
	if (!ksock.initialize(0, 2048))
		return false;
	
	if (ksock.set_address(ip, port)){
		char hello[] = "HELLO0.83";
		ksock.send(hello, sizeof(hello));
		
		unsigned int tout = p2p_GetTime();
		
		while ((!k_socket::check_sockets(0, 100) || !ksock.has_data()) && p2p_GetTime() - tout < KAILLERA_CONNECTION_RESP_MAX_DELAY);
		
		if (ksock.has_data()) {
			
			char srsp[256] = {};
			int srspl = sizeof(srsp) - 1;
			sockaddr_in addr;
			
			kaillera_core_debug("server replied");
			
			if (ksock.check_recv(srsp, &srspl, false, &addr) &&
                addr.sin_addr.s_addr == ksock.addr.sin_addr.s_addr) {
				if (srspl > 9 && strncmp("HELLOD00D", srsp, 9) == 0) {
					
					kaillera_core_debug("logging in");
					
					int game_port = atoi(srsp + 9);
					if (game_port <= 0 || game_port > 65535)
						return false;
					addr.sin_port = htons(game_port);
					KAILLERAC.connection->set_addr(&addr);
					KAILLERAC.USERSTAT = 1;
					KAILLERAC.PLAYERSTAT = -1;
					
					k_instruction ki;
					ki.type = USERLOGN;
					ki.store_string(KAILLERAC.APP);
					ki.store_char(KAILLERAC.conset);
					ki.set_username(KAILLERAC.USERNAME);
					
					KAILLERAC.connection->send_instruction(&ki);

					return true;
				}
			} else {
				if (strcmp("TOO", srsp)==0) {
					kaillera_error_callback("Server is full");
				} else {
					kaillera_error_callback("error connecting to server");
					//protocol different or unrecognized protocol
				}
			}
		}
		
		return false;
	}
	return false;
}

void kaillera_ProcessGeneralInstruction(k_instruction * ki) {
	n02_TRACE();
	switch (ki->type) {
	case USERJOIN:
		{
			unsigned short id = ki->load_short();
			int ping = ki->load_int();
			int conn = ki->load_char();
			kaillera_user_join_callback(ki->user, ping, id, conn);
			break;
		}
	case USERLEAV:
		{
			unsigned short id = ki->load_short();
			char quitmsg[128];
			ki->load_str(quitmsg, 128);
			kaillera_user_leave_callback(ki->user, quitmsg, id);
			break;
		}
	case GAMEMAKE:
		{
			//kaillera_core_debug("GAMEMAKE");

			char gname[128];
			ki->load_str(gname, 128);
			char emulator[128];
			ki->load_str(emulator, 128);
			unsigned int id = ki->load_int();
			
			kaillera_game_create_callback(gname, id, emulator, ki->user);
			
			if (KAILLERAC.game_id_requested) {
				if (strcmp(gname, KAILLERAC.GAME)==0 && strcmp(emulator, KAILLERAC.APP)==0 && strcmp(ki->user, KAILLERAC.USERNAME)==0) {
                    KAILLERAC.game_id = id;
					KAILLERAC.game_id_requested = false;
					KAILLERAC.user_id_requested = true;
					
					KAILLERAC.USERSTAT = 3;
					KAILLERAC.PLAYERSTAT = 0;
					
					kaillera_user_game_create_callback();
				}
			}
			break;
		}
	case INSTRUCTION_GAMESTAT:
		{
			unsigned int id = ki->load_int();
			char status = ki->load_char();
			int players = ki->load_char();
			int maxplayers = ki->load_char();
			kaillera_game_status_change_callback(id, status, players, maxplayers);
			break;
		}
	case INSTRUCTION_GAMESHUT:
		{
			unsigned int id = ki->load_int();
			kaillera_game_close_callback(id);
			if (id==KAILLERAC.game_id){
				kaillera_user_game_closed_callback();
				kaillera_end_game_callback();
				KAILLERAC.USERSTAT = 2;
				KAILLERAC.PLAYERSTAT = -1;
			}
			break;
		}
	case GAMEBEGN:
		{
			//kaillera_core_debug("GAMEBEGN");
            if (KAILLERAC.USERSTAT != 3 || ki->buffer_pos < 4)
                break;
			KAILLERAC.PLAYERSTAT = 1;
			KAILLERAC.throughput = ki->load_short();
			KAILLERAC.dframeno = (KAILLERAC.throughput + 1) * KAILLERAC.conset - 1;
			KAILLERAC.playerno = ki->load_char();					
			int players = ki->load_char();
			kaillera_game_callback(0, KAILLERAC.playerno, players);
			kaillera_core_debug("Server says: delay is %i frames", KAILLERAC.dframeno);
			break;
		}
	case GAMRSLST:
		{
			//kaillera_core_debug("GAMRSLST");

			if (!KAILLERAC.owner)
				kaillera_user_game_joined_callback();

			KAILLERAC.USERSTAT = 3;
			KAILLERAC.PLAYERSTAT = 0;
			int numplayers = (std::min)(ki->load_int(), static_cast<int>(ki->buffer_pos));
			for (int x=0; x < numplayers; x++) {
				char name[32];
				ki->load_str(name, 32);
				int ping = ki->load_int();
				unsigned short id = ki->load_short();
				int conn = ki->load_char();
				kaillera_player_add_callback(name, ping, id, conn);
			}
			break;
		}
	case GAMRJOIN:
		{
			//kaillera_core_debug("GAMRJOIN");
			ki->load_int();
			char username[32];
			ki->load_str(username, 32);					
			int ping = ki->load_int();					
			unsigned short uid = ki->load_short();
			char connset = ki->load_char();

			kaillera_player_joined_callback(username, ping, uid, connset);

			if (KAILLERAC.user_id_requested) {
				if (KAILLERAC.conset == connset && strcmp(username, KAILLERAC.USERNAME)==0) {
					KAILLERAC.user_id = uid;
					KAILLERAC.user_id_requested = false;
					KAILLERAC.USERSTAT = 3;
					KAILLERAC.PLAYERSTAT = 0;
				}
			}
			break;
		}
	case GAMRLEAV:
		{
			unsigned short id;
			kaillera_player_left_callback(ki->user, id = ki->load_short());
			if (id==KAILLERAC.user_id && !KAILLERAC.leave_game_requested) {
				kaillera_user_kicked_callback();
				KAILLERAC.USERSTAT = 2;
				KAILLERAC.PLAYERSTAT = -1;
			}
			break;
		}
	case GAMRDROP:
		{
			int gdpl = ki->load_char();
			if (KAILLERAC.playerno == gdpl) {
				KAILLERAC.USERSTAT = 3;
				KAILLERAC.PLAYERSTAT = 0;
				kaillera_end_game_callback();
			}
			kaillera_player_dropped_callback(ki->user, gdpl);
			break;
		}
	case PARTCHAT:
		kaillera_chat_callback(ki->user, ki->buffer);
		break;
	case GAMECHAT:
		kaillera_game_chat_callback(ki->user, ki->buffer);
		break;
	case MOTDLINE:
		kaillera_motd_callback(ki->user, ki->buffer);
		break;				
	case LONGSUCC:
		{
			KAILLERAC.USERSTAT = KAILLERAC.USERSTAT == 1? 2:KAILLERAC.USERSTAT;
			int gameZ;
			int userZ;
			userZ = ki->load_int();
			gameZ = ki->load_int();
			if (userZ < 0 || gameZ < 0 || userZ > (int)ki->buffer_pos || gameZ > (int)ki->buffer_pos)
				break;
			int x;
			//users
			for(x=0;x<userZ; x++) {
				char name[32];
				ki->load_str(name, 32);
				int ping = ki->load_int();
				int status = ki->load_char();
				unsigned short id = ki->load_short();
				int conn = ki->load_char();
				kaillera_user_add_callback(name, ping, status, id, conn);
			}
			for(x=0;x<gameZ; x++) {
				char gname[128];
				ki->load_str(gname, 128);
				unsigned int id = ki->load_int();
				char emulator[128];
				ki->load_str(emulator, 128);
				char owner[32];
				ki->load_str(owner, 32);
				char users[20];
				ki->load_str(users, 20);
				int status = ki->load_char();
				kaillera_game_add_callback(gname, id, emulator, owner, users, status);
			}
			KAILLERAC.tmoutrsttime = p2p_GetTime();
			break;
		}
	case SERVPING:
		{
			//kaillera_core_debug("PING");
			k_instruction pong;
			pong.type = USERPONG;
			int x = 0;
			while(x<4)
				pong.store_int(x++);
			KAILLERAC.connection->send_instruction(&pong);
			break;
		}
	case LOGNSTAT:
		{
			ki->load_short();
			char lsmsg[128];
			ki->load_str(lsmsg, 128);
			kaillera_login_stat_callback(lsmsg);
			break;
		}
	default:
		return;
	}
}

/////////////////////////////////////////////////

void kaillera_step(int wait_ms){
	n02_TRACE();//kprintf(__FILE__ ":%i", __LINE__);
	if (!KAILLERAC.connection)
		return;
	k_socket::check_sockets(0,wait_ms);
	while (KAILLERAC.connection && KAILLERAC.connection->has_data()){
		//kprintf(__FILE__ ":%i", __LINE__);
		k_instruction ki;
		sockaddr_in saddr;
		if (KAILLERAC.connection->receive_instruction(&ki, false, &saddr)){
			kaillera_ProcessGeneralInstruction(&ki);
		}
	}
	if (KAILLERAC.USERSTAT > 1 && p2p_GetTime() - KAILLERAC.tmoutrsttime > KAILLERA_TIMEOUT_RESET) {
		KAILLERAC.tmoutrsttime = p2p_GetTime();
		k_instruction trst;
		trst.type = TMOUTRST;
		KAILLERAC.connection->send_instruction(&trst);
		//kaillera_core_debug("TMOUTRST");
	}
}

void kaillera_chat_send(char * text) {
	if (KAILLERAC.USERSTAT > 1) {
		k_instruction sgc;
		sgc.type = PARTCHAT;
		sgc.store_string(text);
		KAILLERAC.connection->send_instruction(&sgc);
	}
}
void kaillera_game_chat_send(char * text) {
	if (KAILLERAC.USERSTAT > 1) {
		k_instruction sgc;
		sgc.type = GAMECHAT;
		sgc.store_string(text);
		KAILLERAC.connection->send_instruction(&sgc);
	}
}


void kaillera_kick_user (unsigned short id) {
	if (KAILLERAC.USERSTAT > 1) {
		k_instruction sgc;
		sgc.type = GAMRKICK;
		sgc.store_short(id);
		KAILLERAC.connection->send_instruction(&sgc);
	}
}

void kaillera_join_game(unsigned int id){
	KAILLERAC.game_id_requested = false;
	KAILLERAC.game_id = id;
	KAILLERAC.leave_game_requested = false;
	
	KAILLERAC.owner = false;

	k_instruction jog;
	jog.type = GAMRJOIN;
	jog.store_int(id);
	jog.store_char(0);
	jog.store_int(0);
	jog.store_short(-1);
	jog.store_char(KAILLERAC.conset);
	
	KAILLERAC.user_id_requested = true;
	KAILLERAC.connection->send_instruction(&jog);
}
void kaillera_create_game(char * name) {
	snprintf(KAILLERAC.GAME, sizeof(KAILLERAC.GAME), "%s", name);
	KAILLERAC.game_id_requested = true;
	k_instruction cg;
	cg.type = GAMEMAKE;
	cg.store_string(name);
	cg.store_char(0);
	cg.store_int(-1);

	KAILLERAC.owner = true;

	KAILLERAC.connection->send_instruction(&cg);;
}

void kaillera_leave_game (){
	KAILLERAC.leave_game_requested = true;
	k_instruction lg;
	lg.type = INSTRUCTION_GAMRLEAV;
	lg.store_short(-1);
	KAILLERAC.connection->send_instruction(&lg);
	KAILLERAC.USERSTAT = 2;
	KAILLERAC.PLAYERSTAT = -1;
	kaillera_user_game_closed_callback();
}

void kaillera_start_game() {
	KAILLERAC.leave_game_requested = false;
	k_instruction kx;
	kx.type = INSTRUCTION_GAMEBEGN;
	kx.store_int(-1);
	KAILLERAC.connection->send_instruction(&kx);
}
void kaillera_game_drop(){
	KAILLERAC.leave_game_requested = false;
	k_instruction kx;
	kx.type=GAMRDROP;
	kx.store_char(0);
	KAILLERAC.connection->send_instruction(&kx);
	KAILLERAC.PLAYERSTAT = 0;
	kaillera_end_game_callback();
}

void kaillera_end_game(){
	//kaillera_core_debug("kailleraEndGame");
	k_instruction kx;
	kx.type = GAMRDROP;
	kx.store_char(0);
	KAILLERAC.connection->send_instruction(&kx);
	kaillera_end_game_callback();
}
bool kaillera_is_game_running(){
	return KAILLERAC.USERSTAT == 3 && KAILLERAC.PLAYERSTAT > 1;
}


inline void kaillera_GameStartSequence(int size){
	n02_TRACE();
	KAILLERAC.DATALEN = size;
	KAILLERAC.REQDATALEN = size * KAILLERAC.conset;
	KAILLERAC.USERDATA.reset();
	KAILLERAC.frameno = 0;
	while (KAILLERAC.kaillera_incoming_data_cache.length>0) {
		free(KAILLERAC.kaillera_incoming_data_cache[0]);
		KAILLERAC.kaillera_incoming_data_cache.removei(0);
	}

	while (KAILLERAC.kaillera_gv_queue.length>0) {
		free(KAILLERAC.kaillera_gv_queue[0]);
		KAILLERAC.kaillera_gv_queue.removei(0);
	}

	KAILLERAC.kaillera_incoming_data_cache.clear();
	KAILLERAC.kaillera_gv_queue.clear();

	k_instruction kx;
	kx.type = GAMRSRDY;
	unsigned int ti = p2p_GetTime();
	unsigned int tit = KAILLERA_TIMEOUT_NETSYNC_RETR_INTERVAL + ti;
	KAILLERAC.connection->send_instruction(&kx);
	while (KAILLERAC.PLAYERSTAT == 1) {
		if (KAILLERAC.connection->has_data() ||
            (k_socket::check_sockets(0, 100) && KAILLERAC.connection->has_data())){
			k_instruction ki;
			sockaddr_in saddr;
			if (KAILLERAC.connection->receive_instruction(&ki, false, &saddr)){
				if (ki.type== GAMRSRDY) {
					KAILLERAC.PLAYERSTAT = 2;
					kaillera_core_debug("All players are ready");
					break;
				} else {
					kaillera_ProcessGeneralInstruction(&ki);
				}
			}
		}
		int tx;
		if ((tx = p2p_GetTime() - ti) > KAILLERA_TIMEOUT_NETSYNC) {
			KAILLERAC.PLAYERSTAT = 0;
			break;
		} else {
			kaillera_game_netsync_wait_callback(KAILLERA_TIMEOUT_NETSYNC - tx);
			if (p2p_GetTime() - (tit - KAILLERA_TIMEOUT_NETSYNC_RETR_INTERVAL) >= KAILLERA_TIMEOUT_NETSYNC_RETR_INTERVAL) {
				tit = KAILLERA_TIMEOUT_NETSYNC_RETR_INTERVAL + p2p_GetTime();
				KAILLERAC.connection->resend_message(5);
			}
		}
	}
}
inline void kaillera_ProcessGameInstruction(k_instruction * ki) {
	n02_TRACE();
	if (ki->type==GAMEDATA) {
		
		unsigned short len = ki->load_short();
        if (!len || len > ki->buffer_pos || len % KAILLERAC.conset ||
            len / KAILLERAC.conset > 8 * KAILLERAC.DATALEN ||
            KAILLERAC.kaillera_gv_queue.length + KAILLERAC.conset > 256)
            return;
        char *kd;
		
		if (KAILLERAC.kaillera_incoming_data_cache.length == 256){
			kd = KAILLERAC.kaillera_incoming_data_cache[0];
			KAILLERAC.kaillera_incoming_data_cache.removei(0);
			if (*((unsigned short*)kd) != len)
				kd = (char*)realloc(kd, len + 2);
		} else {
			kd = (char*)malloc(len+2);
		}
		
		*((short*)kd) = len;
		
		char * kdd = kd + 2;
		ki->load_bytes(kdd, len);
		
		//kaillera_core_debug("GAMEDATA %08X  l = %i", *((DWORD*)kdd), *((short*)kd));
		KAILLERAC.kaillera_incoming_data_cache.add(kd);
		int ilen = len / KAILLERAC.conset;
		
		//kaillera_core_debug("CACHESI = %i, PLC = %i, INCL = %i", KAILLERAC.kaillera_incoming_data_cache.length, PACKETLOSSCOUNT, KAILLERAC.connection->in_cache.length);
		
		for (int x = 0; x < len; x+= ilen) {
			char * kds = (char *)malloc(ilen + 2);
			*((short*)kds) = ilen;
			//kaillera_core_debug("GVADD %i, x=%i D: %i", x, ilen, *((DWORD*)(kds+2)));
			memcpy(kds+2, kdd + x, ilen);
			KAILLERAC.kaillera_gv_queue.add(kds);
		}
		
	} else if (ki->type==GAMCDATA) {
		
		//kaillera_core_debug("GAMCDATA");
		
		int index = ki->load_char();
		if (index >= KAILLERAC.kaillera_incoming_data_cache.length ||
		    KAILLERAC.kaillera_gv_queue.length + KAILLERAC.conset > 256)
			return;
		
		char * kd = KAILLERAC.kaillera_incoming_data_cache[index];
		
		short len = *((short*)kd);
		
		char * kdd = kd + 2;
		int ilen = len / KAILLERAC.conset;
		for (int x = 0; x < len; x+= ilen) {
			char * kds = (char *)malloc(ilen + 2);
			*((short*)kds) = ilen;
			//kaillera_core_debug("GVADD %i, x=%i D: %i", x, ilen, *((DWORD*)(kds+2)));
			memcpy(kds+2, kdd + x, ilen);
			KAILLERAC.kaillera_gv_queue.add(kds);
		}
	} else {
		kaillera_ProcessGeneralInstruction(ki);
	}
}

int kaillera_modify_play_values (void * values, int size) {
	n02_TRACE();
	if (KAILLERAC.USERSTAT > 2 && KAILLERAC.PLAYERSTAT > 0) {
		if (KAILLERAC.PLAYERSTAT == 2) {
			KAILLERAC.USERDATA.put_data(values, size);
			if (KAILLERAC.USERDATA.pos >= KAILLERAC.REQDATALEN){
				//outgoing caching goes here
				k_instruction kx;
				kx.type = GAMEDATA;
				kx.store_short(KAILLERAC.REQDATALEN);
				kx.store_bytes(KAILLERAC.USERDATA.buffer, KAILLERAC.REQDATALEN);
				KAILLERAC.connection->send_instruction(&kx);
				KAILLERAC.USERDATA.reset();
			}
			int pix = 0;
			int ttx = 0;
			do {
				if (KAILLERAC.connection->has_data() || (k_socket::check_sockets(0,pix) && KAILLERAC.connection->has_data())){
					k_instruction ki;
					sockaddr_in saddr;
					if (KAILLERAC.connection->receive_instruction(&ki, false, &saddr)){
						kaillera_ProcessGameInstruction(&ki);
					}
				}
				if (KAILLERAC.frameno < KAILLERAC.dframeno) {
					KAILLERAC.frameno++;
					return 0;
				}
				if (KAILLERAC.kaillera_gv_queue.length <= 0) {
					if (ttx == 0) {
						pix++;
						ttx = p2p_GetTime();
					} else {
						unsigned int tttx = p2p_GetTime();
						if (tttx - ttx > 10) {
							ttx = tttx;
							KAILLERAC.connection->resend_message(5);
							pix++;
							if (pix == 500){
								kaillera_core_debug("Lost Connection");
								kaillera_game_drop();
								return -1;
							}
						}
					}
				}
			} while ((KAILLERAC.kaillera_gv_queue.length <= 0) && KAILLERAC.PLAYERSTAT > 1);
			if (KAILLERAC.PLAYERSTAT > 1 && KAILLERAC.kaillera_gv_queue.length > 0) {
				char * kd = KAILLERAC.kaillera_gv_queue[0];
				KAILLERAC.kaillera_gv_queue.removei(0);
				int l = *((short*)kd);
				memcpy(values, kd+2, l);
				free(kd);
				KAILLERAC.frameno++;
				return l;
			} else {
				return -1;
			}
		} else {
			kaillera_GameStartSequence(size);
			return kaillera_modify_play_values(values, size);
		}
	}
	return -1;
}



int kaillera_ping_server(char * host, int port, int limit) {
	k_socket psk;
	if (!psk.initialize(0) || !psk.set_address(host, port))
		return -1;
	k_socket::check_sockets(0,0);
	unsigned int ti = GetTickCount();
	char ping[] = "PING";
	if (!psk.send(ping, sizeof(ping)))
		return -1;
	
	while (!psk.has_data() && (unsigned long)(GetTickCount() - ti) < (unsigned long)limit) {
		k_socket::check_sockets(0,10);
	}
	
	char reply[32];
	int length = sizeof(reply);
	sockaddr_in source{};
	if (!psk.has_data() || !psk.check_recv(reply, &length, false, &source) ||
	    source.sin_addr.s_addr != psk.addr.sin_addr.s_addr || source.sin_port != psk.addr.sin_port ||
	    length < 4 || memcmp(reply, "PONG", 4) != 0)
		return -1;
	return GetTickCount() - ti;
}

