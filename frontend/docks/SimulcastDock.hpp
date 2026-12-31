#pragma once

#include <utility/Simulcast.hpp>

#include <QFrame>
#include <QTimer>

#include <map>

class QLabel;
class QVBoxLayout;

/** Lists the simulcast destinations with their state, and lets the user add, edit and switch them. */
class SimulcastDock : public QFrame {
	Q_OBJECT

public:
	SimulcastDock(VerticalCanvas *vertical, QWidget *parent = nullptr);

private:
	struct Row {
		QLabel *dot;
		QLabel *detail;
		uint64_t bytes = 0;
	};

	void rebuild();
	void refresh();
	void edit(Simulcast::Target target);

	VerticalCanvas *vertical;
	Simulcast *simulcast;
	QVBoxLayout *rows;
	QLabel *upload;
	QTimer timer;
	std::map<QString, Row> shown;
};
