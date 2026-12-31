#pragma once

#include <utility/VerticalCanvas.hpp>

#include <QFrame>

class OBSQTDisplay;
class QCheckBox;
class QComboBox;
class QLabel;
class QSlider;
class QSpinBox;

/** Preview and framing of the vertical picture. */
class VerticalDock : public QFrame {
	Q_OBJECT

public:
	VerticalDock(VerticalCanvas *vertical, QWidget *parent = nullptr);
	~VerticalDock();

private:
	static void draw(void *data, uint32_t cx, uint32_t cy);
	void show(OBSCanvas canvas);
	void refresh();
	void listCameras();
	void store();

	VerticalCanvas *vertical;
	OBSCanvas shown;
	OBSQTDisplay *display;
	QLabel *hint;
	QWidget *controls;
	QCheckBox *enabled;
	QComboBox *layoutBox;
	QComboBox *camera;
	QLabel *cameraLabel;
	QSlider *zoom;
	QSlider *focus;
	QSlider *split;
	QLabel *splitLabel;
	QSpinBox *bitrate;
	bool loading = false;
};
