// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include "gui/gui_utils.h"

#include <QRunnable>
#include <utility>

namespace snowrevery::gui {

namespace {

class LambdaRunnable final : public QRunnable {
 public:
  explicit LambdaRunnable(std::function<void()> func) : func_(std::move(func)) { setAutoDelete(true); }

  void run() override {
    if (func_) {
      func_();
    }
  }

 private:
  std::function<void()> func_;
};

}  // namespace

void StartOnThreadPool(QThreadPool *pool, std::function<void()> fn) {
  if (pool == nullptr || !fn) {
    return;
  }
  pool->start(new LambdaRunnable(std::move(fn)));
}

}  // namespace snowrevery::gui
