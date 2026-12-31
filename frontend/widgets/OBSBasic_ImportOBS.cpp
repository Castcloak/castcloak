#include "OBSBasic.hpp"

#include <models/SceneCollection.hpp>
#include <qt-wrappers.hpp>

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

#include <filesystem>
#include <set>

/* Copies profiles and scene collections from an OBS Studio installation. The originals are only read. */

namespace fs = std::filesystem;

namespace {
struct Found {
	std::string name;
	fs::path path;
};

struct Installation {
	std::vector<Found> profiles;
	std::vector<Found> scenes;

	bool empty() const { return profiles.empty() && scenes.empty(); }
};

/* OBS lets the user move these folders; the place is noted in its global.ini. */
fs::path Location(const fs::path &home, const char *name)
{
	ConfigFile config;
	const fs::path fallback = home.parent_path();
	if (config.Open((home / "global.ini").u8string().c_str(), CONFIG_OPEN_EXISTING) != CONFIG_SUCCESS)
		return fallback / "obs-studio";
	const char *value = config_get_string(config, "Locations", name);
	return (value && *value ? fs::u8path(value) : fallback) / "obs-studio";
}

Installation FindInstallation()
{
	Installation result;
	/* Not GetAppConfigPath: in portable mode that is our own folder. */
	BPtr<char> homePath = os_get_config_path_ptr("obs-studio");
	const fs::path home = fs::u8path(homePath.Get());
	std::error_code error;
	if (!fs::exists(home, error))
		return result;

	for (const auto &entry : fs::directory_iterator(Location(home, "Profiles") / "basic/profiles", error)) {
		ConfigFile config;
		if (config.Open((entry.path() / "basic.ini").u8string().c_str(), CONFIG_OPEN_EXISTING) !=
		    CONFIG_SUCCESS)
			continue;
		const char *name = config_get_string(config, "General", "Name");
		result.profiles.push_back({name && *name ? name : entry.path().filename().u8string(), entry.path()});
	}
	for (const auto &entry : fs::directory_iterator(Location(home, "SceneCollections") / "basic/scenes", error)) {
		if (entry.path().extension() != ".json")
			continue;
		OBSDataAutoRelease data = obs_data_create_from_json_file(entry.path().u8string().c_str());
		if (!data)
			continue;
		const char *name = obs_data_get_string(data, "name");
		result.scenes.push_back({*name ? name : entry.path().stem().u8string(), entry.path()});
	}
	return result;
}

template<typename Taken> std::string UnusedName(const std::string &wanted, Taken taken)
{
	std::string name = wanted;
	for (int i = 1; taken(name); i++)
		name = wanted + (i == 1 ? " (OBS)" : " (OBS " + std::to_string(i) + ")");
	return name;
}

/* Sign-ins belong to OBS Studio's own registration with each platform and would not work here. */
void RemoveSignIns(config_t *config)
{
	for (size_t i = 0; i < config_num_sections(config); i++) {
		const std::string section = config_get_section(config, i);
		for (const char *key : {"Token", "RefreshToken", "ExpireTime", "ScopeVer"})
			config_remove_value(config, section.c_str(), key);
	}
	config_remove_value(config, "Auth", "Type");
	config_remove_value(config, "Panels", "CookieId");
}

void RemoveStreamKeys(const fs::path &file)
{
	OBSDataAutoRelease data = obs_data_create_from_json_file(file.u8string().c_str());
	OBSDataAutoRelease settings = data ? obs_data_get_obj(data, "settings") : nullptr;
	if (settings) {
		for (const char *key : {"key", "stream_id", "password", "bearer_token", "encrypt_passphrase"})
			obs_data_erase(settings, key);
		/* SRT and some custom servers carry the key in the address. */
		const std::string server = obs_data_get_string(settings, "server");
		obs_data_set_string(settings, "server", server.substr(0, server.find('?')).c_str());
	}
	if (!settings || !obs_data_save_json(data, file.u8string().c_str()))
		fs::remove(file);
}

/* Names of source and filter types no installed plugin provides. */
void CollectMissing(obs_data_t *collection, std::set<std::string> &missing)
{
	auto check = [&](obs_data_t *source) {
		const char *versioned = obs_data_get_string(source, "versioned_id");
		const char *id = *versioned ? versioned : obs_data_get_string(source, "id");
		if (*id && !obs_source_get_display_name(id))
			missing.insert(id);
	};
	OBSDataArrayAutoRelease sources = obs_data_get_array(collection, "sources");
	for (size_t i = 0; i < obs_data_array_count(sources); i++) {
		OBSDataAutoRelease source = obs_data_array_item(sources, i);
		check(source);
		OBSDataArrayAutoRelease filters = obs_data_get_array(source, "filters");
		for (size_t j = 0; j < obs_data_array_count(filters); j++) {
			OBSDataAutoRelease filter = obs_data_array_item(filters, j);
			check(filter);
		}
	}
}
} // namespace

void OBSBasic::OfferOBSImport()
{
	if (config_get_bool(App()->GetUserConfig(), "General", "OBSImportOffered"))
		return;
	config_set_bool(App()->GetUserConfig(), "General", "OBSImportOffered", true);
	config_save_safe(App()->GetUserConfig(), "tmp", nullptr);
	if (!FindInstallation().empty())
		ImportFromOBS();
}

void OBSBasic::ImportFromOBS()
{
	const Installation source = FindInstallation();
	if (source.empty()) {
		OBSMessageBox::information(this, QTStr("ImportOBS.Title"), QTStr("ImportOBS.None"));
		return;
	}

	QDialog dialog(this);
	dialog.setWindowTitle(QTStr("ImportOBS.Title"));
	dialog.setMinimumWidth(460);
	auto layout = new QVBoxLayout(&dialog);
	auto text = new QLabel(QTStr("ImportOBS.Text"), &dialog);
	text->setWordWrap(true);
	layout->addWidget(text);

	auto addList = [&](const char *title, const std::vector<Found> &items) {
		auto list = new QListWidget(&dialog);
		for (const Found &item : items) {
			auto entry = new QListWidgetItem(QString::fromStdString(item.name), list);
			entry->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
			entry->setCheckState(Qt::Checked);
		}
		list->setMaximumHeight(130);
		if (!items.empty()) {
			auto label = new QLabel(QTStr(title), &dialog);
			label->setProperty("class", "subtitle");
			layout->addWidget(label);
			layout->addWidget(list);
		} else {
			list->hide();
		}
		return list;
	};
	QListWidget *profileList = addList("ImportOBS.Profiles", source.profiles);
	QListWidget *sceneList = addList("ImportOBS.Scenes", source.scenes);
	auto keys = new QCheckBox(QTStr("ImportOBS.Keys"), &dialog);
	layout->addWidget(keys);

	auto buttons = new QDialogButtonBox(&dialog);
	QPushButton *accept = buttons->addButton(QTStr("ImportOBS.Import"), QDialogButtonBox::AcceptRole);
	setClasses(accept, "button-primary");
	buttons->addButton(QTStr("ImportOBS.Skip"), QDialogButtonBox::RejectRole);
	connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	layout->addWidget(buttons);
	if (dialog.exec() != QDialog::Accepted)
		return;

	int copiedProfiles = 0, copiedScenes = 0;
	QStringList failed;
	std::set<std::string> missing;

	for (size_t i = 0; i < source.profiles.size(); i++) {
		if (profileList->item((int)i)->checkState() != Qt::Checked)
			continue;
		const Found &item = source.profiles[i];
		try {
			const std::string name =
				UnusedName(item.name, [&](const std::string &n) { return !!GetProfileByName(n); });
			const OBSProfile profile = CreateProfile(name);
			for (const char *file : {"basic.ini", "service.json", "streamEncoder.json", "recordEncoder.json"})
				if (fs::exists(item.path / file))
					fs::copy_file(item.path / file, profile.path / file,
						      fs::copy_options::overwrite_existing);
			if (!keys->isChecked() && fs::exists(profile.path / "service.json"))
				RemoveStreamKeys(profile.path / "service.json");
			ConfigFile config;
			if (config.Open(profile.profileFile.u8string().c_str(), CONFIG_OPEN_EXISTING) != CONFIG_SUCCESS)
				throw std::runtime_error("copied profile cannot be read");
			RemoveSignIns(config);
			config_set_string(config, "General", "Name", name.c_str());
			if (config_save_safe(config, "tmp", nullptr) != CONFIG_SUCCESS)
				throw std::runtime_error("copied profile cannot be written");
			copiedProfiles++;
		} catch (const std::exception &error) {
			blog(LOG_ERROR, "[import] profile '%s': %s", item.name.c_str(), error.what());
			failed << QString::fromStdString(item.name);
		}
	}

	for (size_t i = 0; i < source.scenes.size(); i++) {
		if (sceneList->item((int)i)->checkState() != Qt::Checked)
			continue;
		const Found &item = source.scenes[i];
		try {
			const std::string name = UnusedName(
				item.name, [&](const std::string &n) { return !!GetSceneCollectionByName(n); });
			OBSDataAutoRelease data = obs_data_create_from_json_file(item.path.u8string().c_str());
			if (!data)
				throw std::runtime_error("cannot be read");
			obs_data_set_string(data, "name", name.c_str());
			const std::string file = CreateSceneCollection(name).getFilePath().u8string();
			if (!obs_data_save_json_safe(data, file.c_str(), "tmp", nullptr))
				throw std::runtime_error("cannot be written");
			CollectMissing(data, missing);
			copiedScenes++;
		} catch (const std::exception &error) {
			blog(LOG_ERROR, "[import] scene collection '%s': %s", item.name.c_str(), error.what());
			failed << QString::fromStdString(item.name);
		}
	}

	RefreshProfiles(true);
	RefreshSceneCollections(true);
	blog(LOG_INFO, "[import] copied %d profiles and %d scene collections from OBS Studio", copiedProfiles,
	     copiedScenes);

	QString result = QTStr("ImportOBS.Done").arg(copiedProfiles).arg(copiedScenes);
	if (!missing.empty()) {
		QStringList names;
		for (const std::string &id : missing)
			names << QString::fromStdString(id);
		result += "\n\n" + QTStr("ImportOBS.Missing").arg(names.join(", "));
	}
	if (!failed.isEmpty())
		result += "\n\n" + QTStr("ImportOBS.Failed").arg(failed.join(", "));
	OBSMessageBox::information(this, QTStr("ImportOBS.Title"), result);
}
