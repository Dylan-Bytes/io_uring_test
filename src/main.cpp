#include "common.h"
#include "io_uring_ctx.hpp"
#include <benchmark/benchmark.h>
#include <cstddef>
#include <fcntl.h> // 包含open、O_RDONLY等定义
#include <iostream>
#include <memory>
#include <stdexcept>
#include <stdio.h>     // 包含fputc、fprintf等I/O函数
#include <stdlib.h>    // 包含malloc、free等内存函数
#include <string.h>    // 包含内存操作函数
#include <sys/ioctl.h> // 包含ioctl系统调用
#include <sys/stat.h>  // 包含fstat、struct stat等定义
#include <unistd.h>
#include <vector>

void create_test_file(size_t size) {
  int fd =
      open(TEST_FILE.c_str(), O_CREAT | O_WRONLY | O_TRUNC | O_DIRECT, 0644);
  if (fd < 0) {
    throw std::runtime_error("Failed to create test file");
  }

  for (std::size_t i = 0; i < TOTAL_BLOCKS; ++i) {
    Request req(Request::WRITE, 0); // offset 无所谓，只用 buffer
    if (pwrite(fd, req.buffer, TEST_BLOCK_SIZE, i * TEST_BLOCK_SIZE) !=
        TEST_BLOCK_SIZE) {
      close(fd);
      throw std::runtime_error("write test file failed");
    }
  }
  fsync(fd);
  close(fd);
}

void cleanup_test_file() { unlink(TEST_FILE.c_str()); }

// 传统同步读取
static void BM_SyncRead(benchmark::State &state) {
  int fd = open(TEST_FILE.c_str(), O_RDONLY | O_DIRECT);
    if (fd < 0) throw std::runtime_error("open failed for sync read");

    Request aligned_req(Request::READ, 0);  // 复用一个对齐 buffer

    for (auto _ : state) {
        std::size_t offset = 0;
        while (offset < TOTAL_IO_SIZE) {
            ssize_t r = pread(fd, aligned_req.buffer, TEST_BLOCK_SIZE, offset);
            if (r != static_cast<ssize_t>(TEST_BLOCK_SIZE)) {
                state.SkipWithError("sync pread failed");
                break;
            }
            offset += TEST_BLOCK_SIZE;
        }
    }
    close(fd);
}
BENCHMARK(BM_SyncRead)->Unit(benchmark::kMicrosecond)->UseRealTime();

  // io_uring 异步读取
  static void BM_IOUringAsyncRead(benchmark::State & state) {
    IOUringContext uring_ctx;
    int fd = open(TEST_FILE.c_str(), O_RDONLY | O_DIRECT);
    if (fd < 0) {
      std::runtime_error("open test file failed.");
    }

    for (auto _ : state) {
      state.PauseTiming();
      std::size_t offset = 0;
      std::size_t submitted = 0;
      std::size_t completed = 0;

      // 提交一个请求的 lambda
      auto submit_one = [&]() -> bool {
        struct io_uring_sqe *sqe = io_uring_get_sqe(&uring_ctx.ring);
        if (!sqe)
          return false;

        auto req = std::make_unique<Request>(Request::READ, offset);
        io_uring_prep_read(sqe, fd, req->buffer, TEST_BLOCK_SIZE, offset);
        io_uring_sqe_set_data(sqe, req.release());

        offset += TEST_BLOCK_SIZE;
        return true;
      };
      state.ResumeTiming();

      // 1. 把队列打满
      while (submitted < TOTAL_BLOCKS && submitted < QUEUE_DEPTH) {
        if (submit_one())
          ++submitted;
      }
      io_uring_submit(&uring_ctx.ring);

      // 2. 主循环，保持队列满，直到全部完成
      while (completed < TOTAL_BLOCKS) {
        struct io_uring_cqe *cqe = nullptr;
        int ret = io_uring_wait_cqe(&uring_ctx.ring, &cqe);
        if (ret < 0) {
          throw std::runtime_error("io_uring_wait_cqe failed");
        }

        unsigned head;
        unsigned processed = 0;
        io_uring_for_each_cqe(&uring_ctx.ring, head, cqe) {
          ++processed;
          ++completed;

          Request *req = static_cast<Request *>(io_uring_cqe_get_data(cqe));
          std::unique_ptr<Request> guard(req); // 自动释放 buffer

          if (cqe->res != static_cast<int>(TEST_BLOCK_SIZE)) {
            fprintf(stderr, "read error %d\n", cqe->res);
          }
        }
        io_uring_cq_advance(&uring_ctx.ring, processed);

        // 补提交，保持飞行中的请求数 ≈ QUEUE_DEPTH
        while (submitted - completed < QUEUE_DEPTH &&
               submitted < TOTAL_BLOCKS) {
          if (submit_one())
            ++submitted;
        }
        if (submitted > completed) {
          io_uring_submit(&uring_ctx.ring);
        }
      }
    }
    close(fd);
  }
  BENCHMARK(BM_IOUringAsyncRead)->Unit(benchmark::kMicrosecond)->UseRealTime();

  int main(int argc, char **argv) {
    std::cout << "QUEUE_DEPTH: " << QUEUE_DEPTH << std::endl;
    ::benchmark::Initialize(&argc, argv);
    if (::benchmark::ReportUnrecognizedArguments(argc, argv)) {
      return 1;
    }

    // create_test_file(TOTAL_IO_SIZE);
    std::cout << "测试文件: " << TEST_FILE << " ("
              << TOTAL_IO_SIZE / (1024 * 1024) << " MB)" << std::endl;

    ::benchmark::RunSpecifiedBenchmarks();
    // cleanup_test_file();
  }
