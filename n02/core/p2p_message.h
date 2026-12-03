/******************************************************************************
***N***N**Y***Y**X***X*********************************************************
***NN**N***Y*Y****X*X**********************************************************
***N*N*N****Y******X***********************************************************
***N**NN****Y*****X*X************************ Make Date  : Jul 01, 2007 *******
***N***N****Y****X***X*********************** Last Update: Jul 01, 2007 *******
******************************************************************************/
#pragma once
#include "../common/k_socket.h"
#include "p2p_instruction.h"
#include "../stats.h"
#include "../common/odlist.h"
#include <cstdlib>

#define ICACHESIZE 32

#pragma pack(push, 1)

typedef struct {
    unsigned char serial;
    unsigned char length;
} p2p_instruction_head;


#pragma pack(pop)

typedef struct {
    p2p_instruction_head head;
    char body[256];
} p2p_instruction_ptr; 

//extern int PACKETLOSSCOUNT;
//extern int PACKETMISOTDERCOUNT;

//void __cdecl kprintf(char * arg_0, ...);
//void OutputHexx(const void * inb, int len, bool usespace);

class p2p_message : public k_socket {
    unsigned char      last_sent_instruction;
    unsigned char      last_processed_instruction;
	unsigned char      last_cached_instruction;
	oslist<p2p_instruction_ptr, ICACHESIZE> out_cache;
	oslist<p2p_instruction_ptr, ICACHESIZE> in_cache;
public:
	odlist<char*, 1>	ssrv_cache;
	int                 default_ipm;
	int                 dsc;
    p2p_message(){
        addr = {};
        last_sent_instruction = 0;
        last_processed_instruction = 0;
		last_cached_instruction = -1;
        default_ipm = 3;
		dsc = 0;
    }

    ~p2p_message() override
    {
        for (int i = 0; i < ssrv_cache.length; ++i)
            free(ssrv_cache[i]);
    }

    void send_instruction(p2p_instruction * arg_0){
        p2p_message::send((char*)arg_0, arg_0->size());
		////kprintf("Sent:");
		//arg_0->to_string();
    }

	void send_tinst(int type, int flags){
		p2p_instruction kx(type, flags);
        p2p_message::send((char*)&kx, kx.size());
		////kprintf("Sent:");
		//kx.to_string();
    }

	void send_ssrv(char * bf, int bflen, sockaddr_in * arg_addr){
		sockaddr_in sad = addr;
		set_addr(arg_addr);
		char bufferr[1000];
		bufferr[0] = 0;
		memcpy(&bufferr[1], bf, bflen);
		k_socket::send(bufferr, bflen+1);
		set_addr(&sad);
    }

	void send_ssrv(char * bf, int bflen, char * host, int port){
		sockaddr_in sad = addr;
		set_address(host, port);
		char bufferr[1000];
		bufferr[0] = 0;
		memcpy(&bufferr[1], bf, bflen);
		k_socket::send(bufferr, bflen+1);
		set_addr(&sad);
    }

	bool has_ssrv(){
		return ssrv_cache.length > 0;
	}

	int receive_ssrv(char * buf, sockaddr_in * addrr){
		if (ssrv_cache.length > 0) {
			char * bbb = ssrv_cache[0];
			short len;
			memcpy(&len, bbb, sizeof(len));
			memcpy(buf, bbb+2+sizeof(sockaddr_in), len);
			memcpy(addrr, bbb+2, sizeof(sockaddr_in));
			free(bbb);
			ssrv_cache.removei(0);
			return len;
		}
		return 0;
	}

    bool send(char * buf, int len){
        unsigned char vx = last_sent_instruction++;
		p2p_instruction* ibuf = (p2p_instruction*)buf;

        if (out_cache.size() == ICACHESIZE-1) {
			out_cache.removei(0);
        }

		p2p_instruction_ptr kip;
		kip.head.serial = vx;
		kip.head.length = ibuf->write_to_message(kip.body);
		out_cache.add(kip);

        send_message(default_ipm);
        return true;
    }

    bool send_message(int limit){
        char buf[0x1000];
        int len = 1;
        char * buff = buf;
        const int max_t = (std::min)({out_cache.size(), limit, 14});
        *buff++ = max_t;
		////kprintf(__FILE__ "%i", out_cache.size());
        if(max_t > 0) {
            for (int i = 0; i < max_t; i++) {
                int cache_index = out_cache.size() - i -1;
                *(p2p_instruction_head*)buff = out_cache[cache_index].head;
                buff += sizeof(p2p_instruction_head);
                int l;
                memcpy(buff, out_cache[cache_index].body, l = out_cache[cache_index].head.length);
                buff += l;
                len += l + sizeof(p2p_instruction_head);
            }
        }
		if (dsc>0)
			dsc--;
		else
			k_socket::send(buf, len);
        return true;
    }

    bool receive_instruction(p2p_instruction * arg_0, bool leave_in_queue, sockaddr_in* arg_8) {
        char var_8000[1024];
        int var_8004 = 1024;
        if (check_recv(var_8000, &var_8004, leave_in_queue, arg_8)) {
			////kprintf("Received:");
            arg_0->read_from_message(var_8000, var_8004);
			//arg_0->to_string();
            return true;
        }
		return false;
    }

	bool receive_instructionx(p2p_instruction * arg_0) {
        char var_8000[1024];
        int var_8004 = 1024;
        if (check_recvx(var_8000, &var_8004)) {
			////kprintf("Received:");
            arg_0->read_from_message(var_8000, var_8004);
			//arg_0->to_string();
            return true;
        }
		return false;
    }

    bool check_recvx(char *buf, int *len)
    {
        sockaddr_in sender{};
        return check_recv(buf, len, false, &sender);
    }

    bool check_recv(char *buf, int *len, bool leave_in_queue, sockaddr_in *sender) override
    {
        if (has_data_waiting && in_cache.size() == 0)
        {
            char packet[4096];
            int size = sizeof(packet);
            if (k_socket::check_recv(packet, &size, false, &queued_sender))
                cache_packet(packet, size);
        }
        if (in_cache.size() == 0)
            return false;
        *sender = queued_sender;
        *len = in_cache[0].head.length;
        memcpy(buf, in_cache[0].body, *len);
        if (!leave_in_queue)
        {
            last_processed_instruction = in_cache[0].head.serial;
            in_cache.removei(0);
        }
        return true;
    }

private:
    sockaddr_in queued_sender{};

    void cache_packet(const char *packet, int size)
    {
        const unsigned count = static_cast<unsigned char>(packet[0]);
        if (!count && size > 5 && size <= 2000 && ssrv_cache.length == 0)
        {
            char *entry = static_cast<char *>(malloc(size - 1 + 2 + sizeof(sockaddr_in)));
            if (entry)
            {
                const short length = size - 1;
                memcpy(entry, &length, sizeof(length));
                memcpy(entry + 2, &queued_sender, sizeof(queued_sender));
                memcpy(entry + 2 + sizeof(queued_sender), packet + 1, length);
                ssrv_cache.add(entry);
            }
            return;
        }
        if (size < 4 || count == 0 || count >= 15)
            return;
        if (addr.sin_port && (queued_sender.sin_port != addr.sin_port ||
                             queued_sender.sin_addr.s_addr != addr.sin_addr.s_addr))
            return;

        const auto serial = static_cast<unsigned char>(packet[1]);
        const auto fresh = static_cast<unsigned char>(serial - last_cached_instruction);
        if (!fresh || fresh > count)
            return;
        p2p_instruction_ptr entries[14]{};
        for (unsigned i = 0, offset = 1; i < count; ++i)
        {
            if (offset + 2 > static_cast<unsigned>(size))
                return;
            const auto number = static_cast<unsigned char>(packet[offset++]);
            const auto length = static_cast<unsigned char>(packet[offset++]);
            if (!length || offset + length > static_cast<unsigned>(size) ||
                number != static_cast<unsigned char>(serial - i))
                return;
            if (i < fresh)
            {
                auto &entry = entries[fresh - 1 - i];
                entry.head = {number, length};
                memcpy(entry.body, packet + offset, length);
            }
            offset += length;
        }
        if (!addr.sin_port && (fresh != 1 || entries[0].head.length != 161 || entries[0].body[0] != LOGN))
            return;
        for (unsigned i = 0; i < fresh; ++i)
            in_cache.add(entries[i]);
        last_cached_instruction = serial;
    }

public:
    bool has_data(){
        if (in_cache.length == 0)
            return has_data_waiting;
        else
            return true;
    }

    void resend_message(int limit){
        send_message(limit);
    }
};
