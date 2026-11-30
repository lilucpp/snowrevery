#include "gui/title_bar.h"

#include <QApplication>
#include <QWindow>
#include <QtGlobal>

#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
#error "Snowrevery GUI requires Qt 5.15 or later for QWindow::startSystemMove()."
#endif

#include "gui/i18n.h"
#include "gui/icon_provider.h"

namespace snowrevery {
namespace gui {

TitleBar::TitleBar(QWidget *parent) : QWidget(parent) {
  setFixedHeight(36);
  SetupUi();
}

void TitleBar::SetupUi() {
  setObjectName("TitleBar");
  setStyleSheet(
      "#TitleBar {"
      "  background-color: #FFFAFA;"
      "  border: none;"
      "}");

  auto *layout = new QHBoxLayout(this);
  layout->setContentsMargins(12, 0, 0, 0);
  layout->setSpacing(8);

  icon_label_ = new QLabel(this);
  icon_label_->setFixedSize(20, 20);
  icon_label_->setAlignment(Qt::AlignCenter);
  icon_label_->setScaledContents(true);
  icon_label_->setPixmap(IconProvider::GetAppIcon().pixmap(36, 36));
  icon_label_->setStyleSheet("border: none; background: transparent; padding: 0px;");

  title_label_ = new QLabel(Tr("app_name"), this);
  title_label_->setStyleSheet(
      "QLabel {"
      "  font-size: 13px;"
      "  font-weight: 700;"
      "  color: #0F172A;"
      "  background: transparent;"
      "  border: none;"
      "}");

  divider_label_ = new QLabel("|", this);
  divider_label_->setStyleSheet(
      "QLabel {"
      "  font-size: 11px;"
      "  font-weight: normal;"
      "  color: #CBD5E1;"
      "  background: transparent;"
      "  border: none;"
      "  padding: 0px 2px;"
      "}");

  slogan_label_ = new QLabel(Tr("app_slogan"), this);
  slogan_label_->setStyleSheet(
      "QLabel {"
      "  font-size: 12px;"
      "  font-weight: 400;"
      "  color: #64748B;"
      "  background: transparent;"
      "  border: none;"
      "}");

  btn_min_ = new QPushButton("—", this);
  btn_min_->setToolTip("最小化");
  btn_min_->setFixedSize(40, 36);
  btn_min_->setStyleSheet(
      "QPushButton {"
      "  border: none;"
      "  background: transparent;"
      "  color: #475569;"
      "  font-size: 13px;"
      "}"
      "QPushButton:hover {"
      "  background-color: #DCE8F5;"
      "  color: #1E293B;"
      "  border-radius: 4px;"
      "}"
      "QPushButton:pressed {"
      "  background-color: #CBDCEF;"
      "}");

  btn_max_ = new QPushButton("□", this);
  btn_max_->setToolTip("最大化 / 还原");
  btn_max_->setFixedSize(40, 36);
  btn_max_->setStyleSheet(
      "QPushButton {"
      "  border: none;"
      "  background: transparent;"
      "  color: #475569;"
      "  font-size: 13px;"
      "}"
      "QPushButton:hover {"
      "  background-color: #DCE8F5;"
      "  color: #1E293B;"
      "  border-radius: 4px;"
      "}"
      "QPushButton:pressed {"
      "  background-color: #CBDCEF;"
      "}");

  btn_close_ = new QPushButton("✕", this);
  btn_close_->setToolTip("关闭");
  btn_close_->setFixedSize(44, 36);
  btn_close_->setStyleSheet(
      "QPushButton {"
      "  border: none;"
      "  background: transparent;"
      "  color: #475569;"
      "  font-size: 13px;"
      "}"
      "QPushButton:hover {"
      "  background-color: #EF4444;"
      "  color: #FFFFFF;"
      "  border-radius: 4px;"
      "}"
      "QPushButton:pressed {"
      "  background-color: #DC2626;"
      "  color: #FFFFFF;"
      "}");

  layout->addWidget(icon_label_);
  layout->addWidget(title_label_);
  layout->addWidget(divider_label_);
  layout->addWidget(slogan_label_);
  layout->addStretch(1);
  layout->addWidget(btn_min_);
  layout->addWidget(btn_max_);
  layout->addWidget(btn_close_);

  connect(btn_min_, &QPushButton::clicked, this, &TitleBar::OnMinimizeClicked);
  connect(btn_max_, &QPushButton::clicked, this, &TitleBar::OnMaximizeClicked);
  connect(btn_close_, &QPushButton::clicked, this, &TitleBar::OnCloseClicked);

  RetranslateUi();
}

void TitleBar::RetranslateUi() {
  if (title_label_) {
    title_label_->setText(Tr("app_name"));
  }
  if (slogan_label_) {
    slogan_label_->setText(Tr("app_slogan"));
  }
  if (btn_min_) {
    btn_min_->setToolTip(Tr("minimize"));
  }
  if (btn_max_) {
    btn_max_->setToolTip(Tr("maximize"));
  }
  if (btn_close_) {
    btn_close_->setToolTip(Tr("close"));
  }
}

void TitleBar::UpdateMaximizeButton(bool is_maximized) {
  if (is_maximized) {
    btn_max_->setText("❐");
    btn_max_->setToolTip("还原");
  } else {
    btn_max_->setText("□");
    btn_max_->setToolTip("最大化");
  }
}

void TitleBar::OnMinimizeClicked() {
  if (window()) {
    window()->showMinimized();
  }
}

void TitleBar::OnMaximizeClicked() {
  if (!window()) return;
  if (window()->isMaximized()) {
    window()->showNormal();
    UpdateMaximizeButton(false);
  } else {
    window()->showMaximized();
    UpdateMaximizeButton(true);
  }
}

void TitleBar::OnCloseClicked() {
  if (window()) {
    window()->close();
  }
}

void TitleBar::mousePressEvent(QMouseEvent *event) {
  QWidget *win = window();
  drag_started_ = false;
  if (event->button() == Qt::LeftButton && win && !win->isMaximized()) {
    is_dragging_ = true;
    press_global_pos_ = event->globalPos();
    drag_pos_ = event->globalPos() - win->frameGeometry().topLeft();
    event->accept();
    return;
  }
  is_dragging_ = false;
}

void TitleBar::mouseMoveEvent(QMouseEvent *event) {
  QWidget *win = window();
  if (!is_dragging_ || !(event->buttons() & Qt::LeftButton) || !win || win->isMaximized()) {
    return;
  }

  // Defer drag engagement until pointer exceeds threshold once; preserves double-click without deadzone on fallback.
  if (!drag_started_) {
    if ((event->globalPos() - press_global_pos_).manhattanLength() < QApplication::startDragDistance()) {
      return;
    }
    drag_started_ = true;
  }

  if (QWindow *wh = win->windowHandle()) {
    if (wh->startSystemMove()) {
      // WM takes over the interactive move and may swallow the release event.
      is_dragging_ = false;
      drag_started_ = false;
      event->accept();
      return;
    }
  }

  // Fallback for headless/offscreen platforms where startSystemMove() is unsupported.
  win->move(event->globalPos() - drag_pos_);
  event->accept();
}

void TitleBar::mouseReleaseEvent(QMouseEvent *event) {
  if (event->button() == Qt::LeftButton) {
    is_dragging_ = false;
    drag_started_ = false;
  }
  QWidget::mouseReleaseEvent(event);
}

void TitleBar::mouseDoubleClickEvent(QMouseEvent *event) {
  if (event->button() == Qt::LeftButton) {
    is_dragging_ = false;
    drag_started_ = false;
    OnMaximizeClicked();
    event->accept();
  }
}

}  // namespace gui
}  // namespace snowrevery
