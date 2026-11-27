#include "private_file.hpp"

#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <stdexcept>

#include <fcntl.h>
#include <unistd.h>

namespace people {

std::string exactText(double v) {
    char b[40];
    std::snprintf(b, sizeof b, "%a", v);
    return b;
}

bool parseNumber(const std::string& s, double& v) {
    if (s.empty()) return false;
    char* end = nullptr;
    v = std::strtod(s.c_str(), &end);
    return *end == 0 && std::isfinite(v);
}

void writePrivate(const std::string& path, const std::string& data) {
    const std::string part = path + ".part";
    unlink(part.c_str());  // never reuse a leftover: its mode may differ
    const int fd = ::open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) throw std::runtime_error("cannot write " + part + ": " + std::strerror(errno));
    std::size_t done = 0;
    bool ok = true;
    while (ok && done < data.size()) {
        const ssize_t n = ::write(fd, data.data() + done, data.size() - done);
        if (n > 0) done += static_cast<std::size_t>(n);
        else if (n < 0 && errno == EINTR) continue;
        else ok = false;
    }
    ok = ok && ::fsync(fd) == 0;
    ok = (::close(fd) == 0) && ok;
    if (!ok || std::rename(part.c_str(), path.c_str()) != 0) {
        const std::string why = std::strerror(errno);
        unlink(part.c_str());
        throw std::runtime_error("cannot write " + path + ": " + why);
    }
}

}  // namespace people
