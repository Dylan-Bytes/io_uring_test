#pragma once
#include <cstddef>
#include <cstdlib>
#include <liburing.h>
#include <linux/fs.h>
#include <stdexcept>


static unsigned get_optimal_queue_depth() {
    // 读取内核暴露的设备最大队列深度（几乎所有 NVMe 都是 128 或 256）
    FILE* f = fopen("/sys/block/nvme0n1/queue/nr_requests", "r");
    if (f) {
        unsigned depth;
        if (fscanf(f, "%u", &depth) == 1) {
            fclose(f);
            return std::min(512u, depth);  // 上限 256 就够了
        }
        fclose(f);
    }
    return 128;  // 万能保底值
}

static int QUEUE_DEPTH = 1024;
constexpr std::size_t TEST_BLOCK_SIZE = 4096;
constexpr std::size_t TOTAL_IO_SIZE = 1024 * 1024 * 1024; // 1024MB
constexpr std::size_t TOTAL_BLOCKS = TOTAL_IO_SIZE / TEST_BLOCK_SIZE;

struct IOUringContext {
  struct io_uring ring;
  IOUringContext() {
    if (io_uring_queue_init(QUEUE_DEPTH, &ring, 0) < 0) {
      throw std::runtime_error("io_uring init failed.");
    }
  };

  ~IOUringContext() { io_uring_queue_exit(&ring); }
};

struct Request {
  enum Type {
    READ,
    WRITE,
  } type;

  char *buffer;
  size_t offset;

  Request(Type t, std::size_t off) : type(t), offset(off) {
    // 对齐内存
    if (posix_memalign((void **)&buffer, TEST_BLOCK_SIZE, TEST_BLOCK_SIZE) !=
        0) {
      throw std::runtime_error("posix_memalign failed to O_DIRECT buffer.");
    }

    if (type == WRITE) {
      std::fill(buffer, buffer + TEST_BLOCK_SIZE, 'Y');
    }
  }

  Request(const Request&) = delete;
  Request& operator=(const Request&) = delete;

  // 支持移动（可选，但强烈推荐）
  Request(Request&& other) noexcept 
      : type(other.type), buffer(other.buffer), offset(other.offset) {
    other.buffer = nullptr;
  }

  Request& operator=(Request&& other) noexcept {
    if (this != &other) {
      if (buffer) free(buffer);
      buffer = other.buffer;
      offset = other.offset;
      type = other.type;
      other.buffer = nullptr;
    }
    return *this;
  }

  ~Request() {
    if (buffer) {
      free(buffer);
    }
  }
};
