#ifndef SNOWREVERY_SRC_GUI_TITLE_BAR_H_
#define SNOWREVERY_SRC_GUI_TITLE_BAR_H_

#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPoint>
#include <QPushButton>
#include <QWidget>

namespace snowrevery {
namespace gui {

class TitleBar : public QWidget {
  Q_OBJECT

 public:
  explicit TitleBar(QWidget *parent = nullptr);
  ~TitleBar() override = default;

  void UpdateMaximizeButton(bool is_maximized);
  void RetranslateUi();

 protected:
  void mousePressEvent(QMouseEvent *event) override;
  void mouseMoveEvent(QMouseEvent *event) override;
  void mouseReleaseEvent(QMouseEvent *event) override;
  void mouseDoubleClickEvent(QMouseEvent *event) override;

 private slots:
  void OnMinimizeClicked();
  void OnMaximizeClicked();
  void OnCloseClicked();

 private:
  void SetupUi();

  QLabel *icon_label_ = nullptr;
  QLabel *title_label_ = nullptr;
  QLabel *divider_label_ = nullptr;
  QLabel *slogan_label_ = nullptr;
  QPushButton *btn_min_ = nullptr;
  QPushButton *btn_max_ = nullptr;
  QPushButton *btn_close_ = nullptr;

  QPoint drag_pos_;
  QPoint press_global_pos_;
  bool is_dragging_ = false;
  bool drag_started_ = false;
};

}  // namespace gui
}  // namespace snowrevery

#endif  // SNOWREVERY_SRC_GUI_TITLE_BAR_H_
