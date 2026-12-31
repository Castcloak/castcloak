#include "VerticalDock.hpp"

#include <OBSApp.hpp>
#include <utility/display-helpers.hpp>
#include <widgets/OBSQTDisplay.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QLabel>
#include <QSlider>
#include <QSpinBox>
#include <QVBoxLayout>

#include "moc_VerticalDock.cpp"

VerticalDock::VerticalDock(VerticalCanvas *vertical, QWidget *parent) : QFrame(parent), vertical(vertical)
{
	setObjectName("verticalFrame");
	auto layout = new QVBoxLayout(this);
	layout->setContentsMargins(8, 8, 8, 8);
	layout->setSpacing(6);

	enabled = new QCheckBox(QTStr("Vertical.Enable"), this);
	layout->addWidget(enabled);
	hint = new QLabel(QTStr("Vertical.Hint"), this);
	hint->setObjectName("simulcastEmpty");
	hint->setWordWrap(true);
	layout->addWidget(hint);

	display = new OBSQTDisplay(this);
	display->setMinimumSize(90, 160);
	display->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	display->SetDisplayBackgroundColor(QColor(7, 11, 12));
	connect(display, &OBSQTDisplay::DisplayCreated, this,
		[this] { obs_display_add_draw_callback(display->GetDisplay(), draw, this); });
	layout->addWidget(display, 1);

	controls = new QWidget(this);
	auto form = new QFormLayout(controls);
	form->setContentsMargins(0, 0, 0, 0);
	form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
	layoutBox = new QComboBox(controls);
	layoutBox->addItem(QTStr("Vertical.Layout.Fill"));
	layoutBox->addItem(QTStr("Vertical.Layout.Split"));
	layoutBox->addItem(QTStr("Vertical.Layout.Fit"));
	camera = new QComboBox(controls);
	cameraLabel = new QLabel(QTStr("Vertical.Camera"), controls);
	splitLabel = new QLabel(QTStr("Vertical.CameraSize"), controls);
	auto slider = [this](int low, int high) {
		auto result = new QSlider(Qt::Horizontal, controls);
		result->setRange(low, high);
		return result;
	};
	split = slider(20, 60);
	zoom = slider(100, 400);
	focus = slider(0, 100);
	bitrate = new QSpinBox(controls);
	bitrate->setRange(500, 20000);
	bitrate->setSingleStep(500);
	bitrate->setSuffix(" Kbps");
	form->addRow(QTStr("Vertical.Layout"), layoutBox);
	form->addRow(cameraLabel, camera);
	form->addRow(splitLabel, split);
	form->addRow(QTStr("Vertical.Zoom"), zoom);
	form->addRow(QTStr("Vertical.Position"), focus);
	form->addRow(QTStr("Vertical.Bitrate"), bitrate);
	layout->addWidget(controls);

	connect(enabled, &QCheckBox::toggled, this, &VerticalDock::store);
	connect(layoutBox, &QComboBox::currentIndexChanged, this, &VerticalDock::store);
	connect(camera, &QComboBox::currentIndexChanged, this, &VerticalDock::store);
	for (QSlider *item : {split, zoom, focus})
		connect(item, &QSlider::valueChanged, this, &VerticalDock::store);
	connect(bitrate, &QSpinBox::valueChanged, this, &VerticalDock::store);
	connect(vertical, &VerticalCanvas::changed, this, &VerticalDock::refresh);
	refresh();
}

VerticalDock::~VerticalDock()
{
	if (display->GetDisplay())
		obs_display_remove_draw_callback(display->GetDisplay(), draw, this);
	show(nullptr);
}

void VerticalDock::draw(void *data, uint32_t cx, uint32_t cy)
{
	auto self = static_cast<VerticalDock *>(data);
	if (!self->shown)
		return;
	int x, y;
	float scale;
	GetScaleAndCenterPos(VerticalCanvas::Width, VerticalCanvas::Height, cx, cy, x, y, scale);
	gs_viewport_push();
	gs_projection_push();
	gs_ortho(0.0f, VerticalCanvas::Width, 0.0f, VerticalCanvas::Height, -100.0f, 100.0f);
	gs_set_viewport(x, y, int(scale * VerticalCanvas::Width), int(scale * VerticalCanvas::Height));
	obs_render_canvas_texture_src_color_only(self->shown);
	gs_projection_pop();
	gs_viewport_pop();
}

/* The draw callback runs on the graphics thread, so the switch happens under the graphics lock. */
void VerticalDock::show(OBSCanvas canvas)
{
	obs_enter_graphics();
	std::swap(shown, canvas);
	obs_leave_graphics();
}

/* Everything with a picture that is not a scene; the user knows which one is the camera. */
void VerticalDock::listCameras()
{
	QStringList names;
	obs_enum_sources(
		[](void *out, obs_source_t *source) {
			if (obs_source_get_output_flags(source) & OBS_SOURCE_VIDEO)
				*static_cast<QStringList *>(out) << QString::fromUtf8(obs_source_get_name(source));
			return true;
		},
		&names);
	const QString chosen = vertical->settings().camera;
	if (!chosen.isEmpty() && !names.contains(chosen))
		names << chosen;
	names.sort(Qt::CaseInsensitive);
	names.prepend(QString());
	QStringList current;
	for (int i = 0; i < camera->count(); i++)
		current << camera->itemData(i).toString();
	if (current != names) {
		camera->clear();
		for (const QString &name : names)
			camera->addItem(name.isEmpty() ? QTStr("Vertical.NoCamera") : name, name);
	}
	camera->setCurrentIndex(std::max(0, camera->findData(chosen)));
}

void VerticalDock::refresh()
{
	const VerticalCanvas::Settings &settings = vertical->settings();
	loading = true;
	enabled->setChecked(settings.enabled);
	layoutBox->setCurrentIndex((int)settings.layout);
	listCameras();
	split->setValue(qRound(settings.split * 100));
	zoom->setValue(qRound(settings.zoom * 100));
	focus->setValue(qRound(settings.focus * 100));
	bitrate->setValue(settings.bitrate);
	loading = false;

	const bool isSplit = settings.layout == VerticalCanvas::Layout::Split;
	for (QWidget *item : {(QWidget *)camera, (QWidget *)cameraLabel, (QWidget *)split, (QWidget *)splitLabel})
		item->setVisible(isSplit);
	hint->setVisible(!settings.enabled);
	display->setVisible(settings.enabled);
	controls->setVisible(settings.enabled);
	show(vertical->canvas());
}

void VerticalDock::store()
{
	if (loading)
		return;
	VerticalCanvas::Settings next = vertical->settings();
	next.enabled = enabled->isChecked();
	next.layout = (VerticalCanvas::Layout)layoutBox->currentIndex();
	next.camera = camera->currentData().toString();
	next.split = split->value() / 100.0;
	next.zoom = zoom->value() / 100.0;
	next.focus = focus->value() / 100.0;
	next.bitrate = bitrate->value();
	vertical->apply(next);
}
