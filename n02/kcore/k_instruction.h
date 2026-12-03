/******************************************************************************
***N***N**Y***Y**X***X*********************************************************
***NN**N***Y*Y****X*X**********************************************************
***N*N*N****Y******X***********************************************************
***N**NN****Y*****X*X************************ Make Date  : Jul 01, 2007 *******
***N***N****Y****X***X*********************** Last Update: Jul 01, 2007 *******
******************************************************************************/
#pragma once

#include <algorithm>
#include <cstdlib>
#include <cstring>

///////////////////////////////////////////////////////////////////////////////
enum INSTRUCTION{
	INVDNONE, USERLEAV, USERJOIN, USERLOGN, LONGSUCC, SERVPING, USERPONG, PARTCHAT,
	GAMECHAT, TMOUTRST, GAMEMAKE, GAMRLEAV, GAMRJOIN, GAMRSLST, GAMESTAT, GAMRKICK,
	GAMESHUT, GAMEBEGN, GAMEDATA, GAMCDATA, GAMRDROP, GAMRSRDY, LOGNSTAT, MOTDLINE
};
/////////////////////////////////////////////////////////////////////////////*/

//0x00
#define INSTRUCTION_CLNTSKIP INVDNONE
#define INSTRUCTION_USERLEAV USERLEAV
#define INSTRUCTION_USERJOIN USERJOIN
#define INSTRUCTION_USERLOGN USERLOGN
#define INSTRUCTION_LONGSUCC LONGSUCC
#define INSTRUCTION_SERVPING SERVPING
#define INSTRUCTION_USERPONG USERPONG
#define INSTRUCTION_PARTCHAT PARTCHAT
#define INSTRUCTION_GAMECHAT GAMECHAT
#define INSTRUCTION_TMOUTRST TMOUTRST
#define INSTRUCTION_GAMEMAKE GAMEMAKE
#define INSTRUCTION_GAMRLEAV GAMRLEAV
#define INSTRUCTION_GAMRJOIN GAMRJOIN
#define INSTRUCTION_GAMRSLST GAMRSLST
#define INSTRUCTION_GAMESTAT GAMESTAT
#define INSTRUCTION_GAMRKICK GAMRKICK
#define INSTRUCTION_GAMESHUT GAMESHUT
#define INSTRUCTION_GAMEBEGN GAMEBEGN
#define INSTRUCTION_GAMEDATA GAMEDATA
#define INSTRUCTION_GAMCDATA GAMCDATA
#define INSTRUCTION_GAMRDROP GAMRDROP
#define INSTRUCTION_GAMRSRDY GAMRSRDY
#define INSTRUCTION_LOGNSTAT LOGNSTAT
#define INSTRUCTION_MOTDCHAT MOTDLINE




class k_instruction {
public:
	INSTRUCTION type: 8;
    char user[32];
	char * buffer;
    unsigned int buffer_len;
    unsigned int buffer_pos;
    
	k_instruction(){
        type = INVDNONE;
        user[0] = 0;
        buffer_pos = 0;
        buffer_len = 16;
        buffer = (char*)malloc(buffer_len);
        *buffer = 0x00;
    }

    ~k_instruction(){
        free (buffer);
    }

    void clone(k_instruction * arg_0){
        type = arg_0->type;
        strcpy(user, arg_0->user);
        ensure_sized(arg_0->buffer_len);
        memcpy(buffer, arg_0->buffer, arg_0->buffer_pos + 1);
        buffer_pos = arg_0->buffer_pos;
    }

    void ensure_sized(unsigned int arg_0){
        if (arg_0 > buffer_len) {
            for (;buffer_len < arg_0; buffer_len*=2);
            buffer = (char*)realloc(buffer, buffer_len);
        }
    }

    void set_username(char * arg_0){
        size_t length = (std::min)(strlen(arg_0), sizeof(user) - 1);
        memcpy(user, arg_0, length);
        user[length] = 0;
    }

    void store_bytes(const void * arg_0, int arg_4){
        ensure_sized(buffer_pos + arg_4 + 1);
        memcpy(buffer+buffer_pos, arg_0, arg_4);
        buffer_pos += arg_4;
        buffer[buffer_pos] = 0;
    }

    void load_bytes(void * arg_0, unsigned int arg_4){
        if (buffer_pos != 0) {
            int p = (std::min)(arg_4, buffer_pos);
            memcpy(arg_0, buffer, p);
            buffer_pos -= p;
            memmove(buffer, buffer+p, buffer_pos);
            buffer[buffer_pos] = 0;
        }
    }

    void store_string(const char * arg_0){
        store_bytes(arg_0, (int)strlen(arg_0)+1);
    }

    void load_str(char * arg_0, unsigned int arg_4){
        const char *end = static_cast<const char *>(memchr(buffer, 0, buffer_pos));
        unsigned int length = end ? end - buffer : buffer_pos;
        unsigned int copied = (std::min)(length, arg_4 - 1);
        memcpy(arg_0, buffer, copied);
        arg_0[copied] = 0;
        unsigned int consumed = length + (end != nullptr);
        buffer_pos -= consumed;
        memmove(buffer, buffer + consumed, buffer_pos);
        buffer[buffer_pos] = 0;
    }

    void store_int(const unsigned int x){
        for (int i = 0; i < 4; ++i)
            store_char(x >> (8 * i));
    }

	int load_int(){
        unsigned int x = 0;
        for (int i = 0; i < 4; ++i)
            x |= static_cast<unsigned int>(load_char()) << (8 * i);
        return static_cast<int>(x);
    }

    void store_short(const unsigned short x){
        store_char(x);
        store_char(x >> 8);
    }

    void store_char(const unsigned char x){
        store_bytes(&x, 1);
    }

    unsigned char load_char(){
        unsigned char x = 0;
        load_bytes(&x,1);
        return x;
    }

    unsigned short load_short(){
        unsigned short x = load_char();
        return x | (load_char() << 8);
    }

    int write_to_message(char * arg_0, const unsigned int max_len){
        *arg_0 = type;
		int eax = (int)strlen(user) + 2;
        strcpy(arg_0 + 1, user);
		int ebx;
        memcpy(arg_0 + eax, buffer, ebx = (std::min)(max_len - eax, buffer_pos));
		return eax + ebx;
    }

    bool read_from_message(char *p_buffer, int p_buffer_len){
        if (p_buffer_len < 2 || static_cast<unsigned char>(*p_buffer) > MOTDLINE)
            return false;
        const char *end = static_cast<const char *>(memchr(p_buffer + 1, 0, p_buffer_len - 1));
        if (!end)
            return false;
        type = static_cast<INSTRUCTION>(*p_buffer++);
        size_t user_length = std::min<size_t>(end - p_buffer, sizeof(user) - 1);
        memcpy(user, p_buffer, user_length);
        user[user_length] = 0;
        buffer_pos = p_buffer_len - (end - p_buffer) - 2;
        ensure_sized(buffer_pos + 1);
        memcpy(buffer, end + 1, buffer_pos);
        buffer[buffer_pos] = 0;
        return true;
    }
};
