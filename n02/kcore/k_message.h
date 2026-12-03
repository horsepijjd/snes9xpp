/******************************************************************************
***N***N**Y***Y**X***X*********************************************************
***NN**N***Y*Y****X*X**********************************************************
***N*N*N****Y******X***********************************************************
***N**NN****Y*****X*X************************ Make Date  : Jul 01, 2007 *******
***N***N****Y****X***X*********************** Last Update: Jul 01, 2007 *******
******************************************************************************/
#pragma once

#include <deque>
#include <map>
#include <vector>

#include "../common/k_socket.h"
#include "k_instruction.h"
#include "../stats.h"

class k_message : public k_socket {
    struct Packet {
        unsigned short serial;
        std::vector<char> body;
    };

    unsigned short next_sent = 0;
    unsigned short next_received = 0;
    std::deque<Packet> outgoing;
    std::map<unsigned short, std::vector<char>> incoming;

    static unsigned short read_word(const char *data)
    {
        return static_cast<unsigned char>(data[0]) |
               (static_cast<unsigned char>(data[1]) << 8);
    }

    static void append_word(std::vector<char> &data, unsigned short value)
    {
        data.push_back(static_cast<char>(value));
        data.push_back(static_cast<char>(value >> 8));
    }

    void send_message(int limit)
    {
        std::vector<char> data(1, 0);
        for (auto packet = outgoing.rbegin(); packet != outgoing.rend() && limit--; ++packet) {
            if (data.size() + 4 + packet->body.size() > 4096)
                break;
            append_word(data, packet->serial);
            append_word(data, static_cast<unsigned short>(packet->body.size()));
            data.insert(data.end(), packet->body.begin(), packet->body.end());
            ++data[0];
        }
        k_socket::send(data.data(), static_cast<int>(data.size()));
    }

public:
    int default_ipm = 3;

    void send_instruction(k_instruction *instruction)
    {
        char data[4091];
        int length = instruction->write_to_message(data, sizeof(data));
        if (outgoing.size() == 15)
            outgoing.pop_front();
        outgoing.push_back({next_sent++, std::vector<char>(data, data + length)});
        send_message(default_ipm);
    }

    bool receive_instruction(k_instruction *instruction, bool peek, sockaddr_in *source)
    {
        if (has_data_waiting) {
            char data[65507];
            int length = sizeof(data);
            if (k_socket::check_recv(data, &length, false, source) &&
                source->sin_addr.s_addr == addr.sin_addr.s_addr &&
                source->sin_port == addr.sin_port) {
                unsigned char count = data[0];
                int offset = 1;
                for (unsigned int i = 0; i < count && length - offset >= 4; ++i) {
                    unsigned short serial = read_word(data + offset);
                    unsigned short size = read_word(data + offset + 2);
                    offset += 4;
                    if (size > length - offset)
                        break;
                    if (static_cast<unsigned short>(serial - next_received) < 256)
                        incoming.emplace(serial, std::vector<char>(data + offset, data + offset + size));
                    offset += size;
                }
            }
        }

        auto packet = incoming.find(next_received);
        if (packet == incoming.end())
            return false;

        bool valid = instruction->read_from_message(packet->second.data(),
                                                    static_cast<int>(packet->second.size()));
        if (!peek || !valid) {
            incoming.erase(packet);
            ++next_received;
        }
        return valid;
    }

    bool has_data() override
    {
        return has_data_waiting || incoming.find(next_received) != incoming.end();
    }

    void resend_message(int limit)
    {
        ++SOCK_SEND_RETR;
        send_message(limit);
    }
};
