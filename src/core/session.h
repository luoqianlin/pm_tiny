//
// Created by luo on 2021/10/5.
//

#ifndef PM_TINY_SESSION_H
#define PM_TINY_SESSION_H

#include <cstdint>
#include <vector>
#include <map>
#include <algorithm>
#include <ostream>
#include <sstream>
#include <iomanip>
#include <list>
#include <queue>
#include <unistd.h>
#include <memory>
#include <functional>
#include <string>
#include <type_traits>
#include "frame_stream.hpp"
#include "protocol_v3.h"

namespace pm_tiny {

    struct prog_info_t;

    class session_t {

    public:

        session_t(int fd, int fd_type);

        ~session_t();

        session_t(const session_t &) = delete;

        session_t(session_t &&) = delete;

        session_t &operator=(const session_t &) = delete;

        int read();

        int write();

        void close();

        bool is_close() const;

        int get_fd() const;

        int get_fd_type() const;

        int sbuf_size() const;

        std::size_t queued_bytes() const;

        int rbuf_size() const;

        bool sbuf_empty() const;

        bool rbuf_empty() const;
        bool has_partial_request() const { return decoder_.has_buffered_input(); }
        std::uint64_t sent_bytes() const { return sent_bytes_; }

        frame_ptr_t read_frame(int block = 0);

        protocol_message read_message(int block = 0);

        frame_ptr_t get_frame_from_buf();

        int write_frame(const pm_tiny::frame_ptr_t &f, int block = 0);

        int write_command_frame(const pm_tiny::frame_ptr_t &f, int block = 0,
                                std::uint32_t request_id = 0,
                                std::uint8_t flags = 0);

        int write_stream_frame(const pm_tiny::frame_ptr_t &f, int block = 0,
                               bool more = false);
        void write_live_log(const frame_ptr_t &frame);

        void mark_close();

        bool is_marked_close() const;

        int shutdown_read();

        void set_write_notifier(std::function<void()> notifier);

        void clear_write_notifier();

        void set_peer_credentials(pid_t pid, uid_t uid, gid_t gid);

        bool has_peer_credentials() const;

        pid_t peer_pid() const;

        uid_t peer_uid() const;

        gid_t peer_gid() const;

#if PM_TINY_SERVER

        void set_prog(prog_info_t *prog);

        prog_info_t *get_prog();

#endif
    private:
        int fd_ = -1;
        int fd_type_ = 0;
        int fsbuf_size_ = 0;
        int frbuf_size_ = 0;
        int fd_nonblock_ = 0;
        std::deque<frame_ptr_t> recv_buf = {};//last item as tmp buffer
        std::deque<protocol_message> recv_messages_ = {};
        std::deque<frame_ptr_t> send_buf = {};
        std::size_t queued_bytes_ = 0;
        std::size_t send_offset_ = 0;
        std::uint64_t sent_bytes_ = 0;
        frame_t recv_frame_buf_;
        protocol_decoder decoder_;
        std::uint16_t current_message_type_ = 0;
        std::uint32_t current_request_id_ = 0;
        std::uint32_t next_request_id_ = 1;
        bool mark_closed_ = false;
        bool live_log_skipping_ = false;
        std::function<void()> write_notifier_;
        bool has_peer_credentials_ = false;
        pid_t peer_pid_ = -1;
        uid_t peer_uid_ = static_cast<uid_t>(-1);
        gid_t peer_gid_ = static_cast<gid_t>(-1);
#if PM_TINY_SERVER
        prog_info_t *prog_ = nullptr;

#endif
    };

    using session_ptr_t = std::shared_ptr<pm_tiny::session_t>;
}


#endif //PM_TINY_SESSION_H
