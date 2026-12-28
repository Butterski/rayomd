// SPDX-License-Identifier: Apache-2.0

#include "file_pieces.h"

#include <algorithm>
#include <utility>

#ifndef _WIN32
#include <cerrno>
#include <climits>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>
#endif

namespace RayoMd::File {

void Pieces::Add(std::string&& data) {
    outside += data.size();
    pieces.emplace_back();
    pieces.back().at = bytes.size();
    pieces.back().data = std::move(data);
}

void Pieces::Add(std::shared_ptr<const std::string> held) {
    outside += held->size();
    pieces.emplace_back();
    pieces.back().at = bytes.size();
    pieces.back().held = *held;
    pieces.back().keeper = std::move(held);
}

void Pieces::Add(Piece&& piece) {
    outside += piece.Size();
    pieces.push_back(std::move(piece));
}

void Pieces::Clear() {
    bytes.clear();
    pieces.clear();
    outside = 0;
}

#ifndef _WIN32
namespace {

// What a file is read and written by at a time. 16 KiB more or less changed nothing, 256 KiB cost the faults of
// its buffer, and the whole file at once those of all its pages.
constexpr size_t kChunkBytes = size_t(64) << 10;

// Ranges of memory written one after the other, several with a call.
class Writer {
public:
    explicit Writer(int fd) : fd_(fd) {}

    // `data` stays where it is until Flush.
    bool Put(std::string_view data) {
        if (data.empty()) return true;
        if (count_ == kMostRanges && !Flush()) return false;
        ranges_[count_].iov_base = const_cast<char*>(data.data());
        ranges_[count_].iov_len = data.size();
        count_++;
        return true;
    }
    bool Flush() {
        struct iovec* next = ranges_;
        while (count_ != 0) {
            const ssize_t written = ::writev(fd_, next, count_);
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) return false;
            size_t taken = static_cast<size_t>(written);
            for (; count_ != 0 && taken >= next->iov_len; next++, count_--) taken -= next->iov_len;
            if (count_ == 0) break;
            next->iov_base = static_cast<char*>(next->iov_base) + taken;
            next->iov_len -= taken;
        }
        return true;
    }

private:
    static constexpr int kMostRanges = 16;   // POSIX's least IOV_MAX
    const int fd_;
    int count_ = 0;
    struct iovec ranges_[kMostRanges];
};

// `size` bytes of `fd`, or fewer at its end or on an error.
size_t Read(int fd, char* to, size_t size) {
    size_t read = 0;
    while (read < size) {
        const ssize_t got = ::read(fd, to + read, size - read);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        read += static_cast<size_t>(got);
    }
    return read;
}

// The file of `piece` after what `writer` was given; its checksum goes into the output's own bytes, `before`
// bytes of other pieces after where the first of them is in the file.
Written Copy(int output, Writer& writer, const Pieces::Piece& piece, std::string& bytes, uint64_t before,
    std::unique_ptr<char[]>& buffer) {
    FileIdentity now;
    const int fd = OpenRegular(piece.file->path, now);
    if (fd < 0) return Written::Changed;
    const size_t step = piece.encode != nullptr ? kChunkBytes / 4 * 3 : kChunkBytes;
    if (!buffer) buffer.reset(new char[2 * kChunkBytes]);   // what is read, then what is made of it
    Written result = now == piece.file->identity ? Written::Yes : Written::Changed;
    uint32_t sum = 0;
    for (uint64_t left = now.size; left != 0 && result == Written::Yes;) {
        const size_t size = static_cast<size_t>(std::min<uint64_t>(left, step));
        if (Read(fd, buffer.get(), size) != size) {
            result = Written::Changed;
            break;
        }
        left -= size;
        const auto* const data = reinterpret_cast<const uint8_t*>(buffer.get());
        std::string_view made(buffer.get(), size);
        if (piece.encode != nullptr) {
            char* const out = buffer.get() + kChunkBytes;
            made = std::string_view(out, static_cast<size_t>(piece.encode(data, size, out) - out));
        }
        if (piece.sum != nullptr) {
            sum = piece.sum(data, size, sum);
            for (const size_t at : piece.sums) {
                if (left != 0) break;
                for (int byte = 0; byte < 4; byte++) bytes[at + byte] = static_cast<char>(sum >> (8 * byte));
            }
        }
        if (!writer.Put(made) || !writer.Flush()) result = Written::No;
    }
    // Of a file read at once the checksum was there before the bytes that hold it were written.
    if (result == Written::Yes && piece.sum != nullptr && now.size > step &&
        ::pwrite(output, &bytes[piece.sums[0]], 4, static_cast<off_t>(piece.sums[0] + before)) != 4) {
        result = Written::No;
    }
    const int error = errno;
    ::close(fd);
    errno = error;
    return result;
}

} // namespace

Written WriteAll(const Path& path, Pieces& output) {
    const bool anyFile = std::any_of(output.pieces.begin(), output.pieces.end(), [](const Pieces::Piece& piece) { return piece.file != nullptr; });
    if (anyFile) {
        // Nothing has been written yet, and a pipe that is not opened here can be opened again.
        struct stat info;
        FileIdentity there;
        if (::stat(path.c_str(), &info) == 0) {
            if (!S_ISREG(info.st_mode)) return Written::Changed;
            IdentityOf(info, there);
            for (const Pieces::Piece& piece : output.pieces) {
                if (piece.file && piece.file->identity.volume == there.volume && piece.file->identity.index == there.index)
                    return Written::Changed;
            }
        }
    }
    uint64_t oldSize = 0;
    const int fd = OpenOutput(path, false, oldSize);
    if (fd < 0) return Written::No;
    Writer writer(fd);
    std::unique_ptr<char[]> buffer;
    Written result = Written::Yes;
    const auto put = [&](std::string_view data) {
        if (!writer.Put(data)) result = Written::No;
    };
    size_t from = 0;       // of the output's own bytes
    uint64_t before = 0;   // the bytes of pieces written
    for (const Pieces::Piece& piece : output.pieces) {
        put(std::string_view(output.bytes).substr(from, piece.at - from));
        from = piece.at;
        if (result != Written::Yes) break;
        if (piece.file) result = Copy(fd, writer, piece, output.bytes, before, buffer);
        else put(piece.Bytes());
        if (result != Written::Yes) break;
        before += piece.Size();
    }
    if (result == Written::Yes) put(std::string_view(output.bytes).substr(from));
    if (result == Written::Yes && !writer.Flush()) result = Written::No;
    if (!CloseOutput(fd, oldSize, output.Size(), result == Written::Yes) && result == Written::Yes) result = Written::No;
    return result;
}
#endif

} // namespace RayoMd::File
