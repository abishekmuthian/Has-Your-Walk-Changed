// How gait-analyse hands a segment to gait-resmgr: devctl(DCMD_GAIT_SEGMENT) on /dev/gait/ctl,
// opened for writing. The data is people::encode(SegmentRequest); the reply, in the same buffer,
// people::encode(SegmentReply) followed by a NUL byte (the rest of the buffer still holds the
// request). QNX only.
#pragma once

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <string>
#include <vector>

#include <devctl.h>

#include "people/service.hpp"

// The size in the command is not used: the message is as long as the request.
#define DCMD_GAIT_SEGMENT __DIOTF(_DCMD_MISC, 0x47, int)

namespace gait_resmgr {

constexpr std::size_t kMaxMessage = 1 << 20;   // a segment message is about 80 kB with a picture
constexpr std::size_t kMinReplyRoom = 16384;

// 0 and the reply, or the error number devctl gave (the reply is then untouched).
inline int sendSegment(int fd, const people::SegmentRequest& request, people::SegmentReply& reply) {
    const std::string text = people::encode(request);
    if (text.size() > kMaxMessage) return E2BIG;
    std::vector<char> buffer(std::max(text.size(), kMinReplyRoom), 0);
    std::memcpy(buffer.data(), text.data(), text.size());
    int replied = 0;
    const int err = devctl(fd, DCMD_GAIT_SEGMENT, buffer.data(), buffer.size(), &replied);
    if (err != EOK) return err;
    try {
        reply = people::decodeReply(std::string(buffer.data(), strnlen(buffer.data(), buffer.size())));
    } catch (const std::exception&) {
        return EBADMSG;
    }
    return EOK;
}

}  // namespace gait_resmgr
