// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMessageBox>
#include <QStandardPaths>
#include <iostream>
#include <memory>
#include <string>

#include "common/app_paths.h"
#include "common/logger.h"
#include "common/machine_key_provider.h"
#include "common/system_env.h"
#include "gui/i18n.h"
#include "gui/icon_provider.h"
#include "gui/main_window.h"
#include "gui/theme_manager.h"
#include "service/index_config.h"
#include "service/index_pipeline.h"
#include "service/worker_guard.h"
#include "storage/storage_engine.h"

namespace {

#ifndef SNOWREVERY_VERSION
#define SNOWREVERY_VERSION "0.5.1"
#endif

constexpr int kSingleInstanceConnectTimeoutMs = 500;
constexpr int kSingleInstanceWriteTimeoutMs = 1000;
constexpr int kSingleInstanceHashHexLen = 16;
constexpr int kDefaultFontPointSizeWin = 9;
constexpr int kDefaultFontPointSizePosix = 10;
constexpr size_t kGuiLogMaxMb = 10;
constexpr size_t kGuiLogMaxBytes = kGuiLogMaxMb * 1024ULL * 1024ULL;
constexpr size_t kGuiLogFileCount = 3;

void ConfigureWindowsProcess() {
#ifdef _WIN32
  // Enable Per-Monitor DPI Awareness V2 on Windows 10/11 to avoid blurry OS bitmap scaling.
  HMODULE user32 = LoadLibraryA("user32.dll");
  if (user32 != nullptr) {
    using SetProcessDpiAwarenessContextFunc = BOOL(WINAPI *)(void *);
    auto set_context =
        reinterpret_cast<SetProcessDpiAwarenessContextFunc>(GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
    if (set_context != nullptr) {
      constexpr intptr_t kDpiContextPerMonitorAwareV2 = -4;
      set_context(reinterpret_cast<void *>(kDpiContextPerMonitorAwareV2));
    } else {
      HMODULE shcore = LoadLibraryA("shcore.dll");
      if (shcore != nullptr) {
        using SetProcessDpiAwarenessFunc = HRESULT(WINAPI *)(int);
        auto set_awareness =
            reinterpret_cast<SetProcessDpiAwarenessFunc>(GetProcAddress(shcore, "SetProcessDpiAwareness"));
        if (set_awareness != nullptr) {
          constexpr int kProcessPerMonitorDpiAware = 2;
          set_awareness(kProcessPerMonitorDpiAware);
        }
        FreeLibrary(shcore);
      }
    }
    FreeLibrary(user32);
  }

  // Set explicit AppUserModelID so Windows Taskbar correctly associates the taskbar button and icon.
  HMODULE shell32 = LoadLibraryA("shell32.dll");
  if (shell32 != nullptr) {
    using SetAppIDFunc = HRESULT(WINAPI *)(PCWSTR);
    auto set_app_id = reinterpret_cast<SetAppIDFunc>(GetProcAddress(shell32, "SetCurrentProcessExplicitAppUserModelID"));
    if (set_app_id != nullptr) {
      set_app_id(L"Snowrevery.DesktopSearch.Client.v1");
    }
    FreeLibrary(shell32);
  }
#endif
}

void ConfigureQtApplication(QApplication &app) {
  QApplication::setQuitOnLastWindowClosed(false);
  QApplication::setApplicationName("Snowrevery");
  QApplication::setApplicationDisplayName("Snowrevery");
  QApplication::setApplicationVersion(SNOWREVERY_VERSION);
  QApplication::setWindowIcon(snowrevery::gui::IconProvider::GetAppIcon());

  QFont app_font;
#ifdef _WIN32
  app_font.setFamily("Microsoft YaHei UI");
  app_font.setPointSize(kDefaultFontPointSizeWin);
#elif defined(__APPLE__)
  app_font.setFamily(".AppleSystemUIFont");
  app_font.setPointSize(kDefaultFontPointSizePosix);
#else
  app_font.setFamily("Noto Sans CJK SC");
  app_font.setPointSize(kDefaultFontPointSizePosix);
#endif
  app_font.setWeight(QFont::Normal);
  app_font.setStyleStrategy(QFont::PreferAntialias);
  QApplication::setFont(app_font);

  snowrevery::gui::ThemeManager::ApplyDefaultTheme(app);
}

struct GuiCliOptions {
  QString db_path;
  QString worker_bin;
  QString dict_dir;
  bool has_log_level = false;
  QString log_level;
  bool set_log_console = false;
  bool log_console_val = false;
  bool log_sync = false;
  bool debug = false;
  bool set_dt_log = false;
  bool dt_log_val = false;
  QString dt_log_path;
};

GuiCliOptions ParseGuiCliOptions(const QApplication &app) {
  QCommandLineParser parser;
  parser.setApplicationDescription("Snowrevery Desktop Search Engine");
  parser.addHelpOption();
  parser.addVersionOption();

  const QCommandLineOption db_option(QStringList() << "d" << "db", "Path to encrypted SQLite3MC database file.",
                                     "path");
  const QCommandLineOption worker_option(QStringList() << "w" << "worker", "Path to snowrevery-worker binary.", "path");
  const QCommandLineOption dict_option(QStringList() << "dict", "Path to Jieba dictionary directory.", "path");
  const QCommandLineOption log_level_option(QStringList() << "log-level",
                                            "Set logging level (trace, debug, info, warn, error).", "level");
  const QCommandLineOption log_console_option(QStringList() << "log-console",
                                              "Mirror logs to console stdout (debugging).");
  const QCommandLineOption no_log_console_option(QStringList() << "no-log-console",
                                                 "Disable console stdout logging for maximum performance.");
  const QCommandLineOption log_sync_option(QStringList() << "log-sync",
                                           "Enable synchronous log flushing (flush immediately on each write).");
  const QCommandLineOption debug_option(
      QStringList() << "debug", "Enable debug mode (equivalent to --log-level=debug --log-console --log-sync).");
  const QCommandLineOption dt_log_option(QStringList() << "doctotext-logging",
                                         "Enable DocToText verbose logging to file.");
  const QCommandLineOption no_dt_log_option(QStringList() << "no-doctotext-logging",
                                            "Disable DocToText verbose logging.");
  const QCommandLineOption dt_log_path_option(QStringList() << "doctotext-log-path",
                                              "Set path for DocToText verbose log file.", "path");

  parser.addOption(db_option);
  parser.addOption(worker_option);
  parser.addOption(dict_option);
  parser.addOption(log_level_option);
  parser.addOption(log_console_option);
  parser.addOption(no_log_console_option);
  parser.addOption(log_sync_option);
  parser.addOption(debug_option);
  parser.addOption(dt_log_option);
  parser.addOption(no_dt_log_option);
  parser.addOption(dt_log_path_option);

  parser.process(app);

  GuiCliOptions opts;
  opts.db_path = parser.value(db_option);
  opts.worker_bin = parser.value(worker_option);
  opts.dict_dir = parser.value(dict_option);
  opts.has_log_level = parser.isSet(log_level_option);
  opts.log_level = parser.value(log_level_option);
  if (parser.isSet(log_console_option)) {
    opts.set_log_console = true;
    opts.log_console_val = true;
  } else if (parser.isSet(no_log_console_option)) {
    opts.set_log_console = true;
    opts.log_console_val = false;
  }
  opts.log_sync = parser.isSet(log_sync_option);
  opts.debug = parser.isSet(debug_option);
  if (parser.isSet(dt_log_option)) {
    opts.set_dt_log = true;
    opts.dt_log_val = true;
  } else if (parser.isSet(no_dt_log_option)) {
    opts.set_dt_log = true;
    opts.dt_log_val = false;
  }
  if (parser.isSet(dt_log_path_option)) {
    opts.dt_log_path = parser.value(dt_log_path_option);
  }
  return opts;
}

QString ResolveGuiAppDataDir() {
  QString app_data_dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
  if (app_data_dir.isEmpty()) {
    app_data_dir = QString::fromStdString(snowrevery::common::AppPaths::ResolveAppDataDir());
  }
  QDir().mkpath(app_data_dir);
  return app_data_dir;
}

bool TryActivateExistingInstance(const QString &instance_server_name) {
  QLocalSocket existing_socket;
  existing_socket.connectToServer(instance_server_name);
  if (!existing_socket.waitForConnected(kSingleInstanceConnectTimeoutMs)) {
    return false;
  }
  existing_socket.write("ACTIVATE\n");
  existing_socket.waitForBytesWritten(kSingleInstanceWriteTimeoutMs);
  existing_socket.disconnectFromServer();
  std::cout << "[Snowrevery] Another GUI instance is already running; activated existing window.\n";
  return true;
}

QLocalServer *AcquireSingleInstanceServer(QApplication &app, const QString &app_data_dir) {
  const QString instance_server_name =
      "snowrevery_gui_" + QString(QCryptographicHash::hash(app_data_dir.toUtf8(), QCryptographicHash::Sha1)
                                      .toHex()
                                      .left(kSingleInstanceHashHexLen));
  if (TryActivateExistingInstance(instance_server_name)) {
    return nullptr;
  }

  QLocalServer::removeServer(instance_server_name);
  auto *instance_server = new QLocalServer(&app);
  if (!instance_server->listen(instance_server_name)) {
    std::cerr << "[Main] Warning: Failed to start single-instance listener on " << instance_server_name.toStdString()
              << ": " << instance_server->errorString().toStdString() << '\n';
  }
  return instance_server;
}

std::shared_ptr<snowrevery::service::IndexConfig> LoadGuiIndexConfig(const QString &app_data_dir,
                                                                     const GuiCliOptions &cli_opts,
                                                                     bool *out_config_loaded) {
  auto config = std::make_shared<snowrevery::service::IndexConfig>();
  const QString config_path = app_data_dir + "/config.json";
  config->set_config_path(config_path.toStdString());

  const bool config_loaded = config->LoadFromFile(config_path.toStdString());
  if (!config_loaded || config->GetIndexedDirectories().empty()) {
    for (const auto &dir : snowrevery::common::AppPaths::ResolveDefaultIndexedDirectories()) {
      config->AddIndexedDirectory(dir);
    }
    config->SaveToFile(config_path.toStdString());
  }

  snowrevery::gui::I18n::Instance().SetLanguage(config->ui_language());
  QApplication::setApplicationDisplayName(snowrevery::gui::Tr("app_title"));

  if (config->doctotext_log_path().empty()) {
    config->set_doctotext_log_path((app_data_dir + "/logs/doctotext.log").toStdString());
  }
  if (cli_opts.set_dt_log) {
    config->set_doctotext_logging(cli_opts.dt_log_val);
  }
  if (!cli_opts.dt_log_path.isEmpty()) {
    config->set_doctotext_log_path(cli_opts.dt_log_path.toStdString());
  }
  if (out_config_loaded != nullptr) {
    *out_config_loaded = config_loaded;
  }
  return config;
}

struct EffectiveLoggingConfig {
  spdlog::level::level_enum level = spdlog::level::info;
  bool enable_console = false;
  bool enable_sync = false;
};

EffectiveLoggingConfig InitGuiLogging(const snowrevery::service::IndexConfig &config, const GuiCliOptions &opts,
                                      const QString &app_data_dir) {
  EffectiveLoggingConfig effective;
  std::string log_level_str = config.log_level();
  effective.enable_console = config.log_console();
  effective.enable_sync = config.log_sync();

  if (opts.debug) {
    log_level_str = "debug";
    effective.enable_console = true;
    effective.enable_sync = true;
  } else {
    if (opts.has_log_level) {
      log_level_str = opts.log_level.toStdString();
    }
    if (opts.set_log_console) {
      effective.enable_console = opts.log_console_val;
    }
    if (opts.log_sync) {
      effective.enable_sync = true;
    }
  }

  effective.level = snowrevery::common::Logger::ParseLevel(log_level_str);
  const QString log_path = app_data_dir + "/logs/snowrevery.log";
  snowrevery::common::Logger::Init(log_path.toStdString(), kGuiLogMaxBytes, kGuiLogFileCount, effective.enable_console,
                                   effective.level);
  snowrevery::common::Logger::SetSyncMode(effective.enable_sync);

  LOG_INFO("========================================================");
  LOG_INFO("   Snowrevery Desktop Search Engine Starting (v{})", SNOWREVERY_VERSION);
  LOG_INFO("   AppData Directory: {}", app_data_dir.toStdString());
  LOG_INFO("   Rolling Log File:  {} ({} files x {}MB)", log_path.toStdString(), kGuiLogFileCount, kGuiLogMaxMb);
  LOG_INFO("   Logging Level:     {} | Console: {} | Sync Flush: {}",
           snowrevery::common::Logger::LevelToString(effective.level),
           effective.enable_console ? "ENABLED" : "DISABLED", effective.enable_sync ? "ENABLED" : "DISABLED");
  LOG_INFO("========================================================");
  return effective;
}

std::shared_ptr<snowrevery::storage::StorageEngine> OpenGuiStorageEngine(const snowrevery::service::IndexConfig &config,
                                                                         const QString &app_data_dir,
                                                                         const QString &db_path,
                                                                         const QString &dict_dir) {
  auto storage_engine = std::make_shared<snowrevery::storage::StorageEngine>();
  storage_engine->SetResourceProfile(config.resource_profile());
  const auto key_result = snowrevery::common::MachineKeyProvider::GetOrCreateDatabaseKey(app_data_dir.toStdString());
  if (!key_result.success) {
    QMessageBox::critical(nullptr, snowrevery::gui::Tr("err_key_title"),
                          snowrevery::gui::Tr("err_key_msg").arg(QString::fromStdString(key_result.error_message)));
    return nullptr;
  }

  const bool db_opened = storage_engine->OpenWithLegacyMigration(
      db_path.toStdString(), key_result.encryption_key, snowrevery::common::MachineKeyProvider::kDefaultLegacyKey,
      dict_dir.toStdString());
  if (!db_opened) {
    QMessageBox::critical(nullptr, snowrevery::gui::Tr("err_startup_title"),
                          snowrevery::gui::Tr("err_db_open_msg").arg(db_path));
    return nullptr;
  }
  return storage_engine;
}

std::shared_ptr<snowrevery::service::WorkerGuard> InitGuiWorkerGuard(const snowrevery::service::IndexConfig &config,
                                                                     const QString &app_data_dir,
                                                                     const QString &worker_bin,
                                                                     const EffectiveLoggingConfig &logging) {
  auto worker_guard = std::make_shared<snowrevery::service::WorkerGuard>();
  snowrevery::service::WorkerLoggingOptions worker_opts;
  worker_opts.level = snowrevery::common::Logger::LevelToString(logging.level);
  worker_opts.enable_console = logging.enable_console;
  worker_opts.enable_sync = logging.enable_sync;
  worker_opts.doctotext_logging = config.doctotext_logging();
  worker_opts.doctotext_log_path = config.doctotext_log_path();
  worker_opts.embedded_image_ocr = config.enable_embedded_image_ocr();
  worker_opts.parse_embedded_files = config.enable_embedded_files();
  worker_opts.worker_log_dir = (app_data_dir + "/logs").toStdString();
  worker_guard->SetLoggingOptions(worker_opts);
  if (!worker_guard->Init(worker_bin.toStdString(), config.worker_count(),
                          snowrevery::service::WorkerGuard::kDefaultTimeoutMs)) {
    std::cerr << "[Warning] Worker guard failed to spawn workers immediately. "
              << "Workers will be lazily initialized or retried." << '\n';
  }
  return worker_guard;
}

void BindSingleInstanceListener(QLocalServer *instance_server, snowrevery::gui::MainWindow *main_window) {
  QObject::connect(instance_server, &QLocalServer::newConnection, [main_window, instance_server]() {
    QLocalSocket *client = instance_server->nextPendingConnection();
    if (client == nullptr) {
      return;
    }
    QObject::connect(client, &QLocalSocket::disconnected, client, &QLocalSocket::deleteLater);
    QObject::connect(client, &QLocalSocket::readyRead, [main_window, client]() {
      const QByteArray msg = client->readAll();
      if (msg.contains("ACTIVATE")) {
        main_window->ShowAndActivate();
      }
    });
  });
}

}  // namespace

int main(int argc, char *argv[]) {
  // Cap glibc malloc arenas early before spawning Qt/worker/SQLite threads
  // to avoid multi-64MB arena slab retention after bulk indexing.
  constexpr int kDefaultMallocArenas = 2;
  snowrevery::common::SystemEnv::ConfigureAllocator(kDefaultMallocArenas);
  ConfigureWindowsProcess();

#if QT_VERSION >= QT_VERSION_CHECK(5, 6, 0)
  QCoreApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
  QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
#endif
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
  QGuiApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
#endif

  QApplication app(argc, argv);
  ConfigureQtApplication(app);
  const GuiCliOptions cli_opts = ParseGuiCliOptions(app);

  const QString app_data_dir = ResolveGuiAppDataDir();
  auto *instance_server = AcquireSingleInstanceServer(app, app_data_dir);
  if (instance_server == nullptr) {
    return 0;
  }

  bool config_loaded = false;
  auto config = LoadGuiIndexConfig(app_data_dir, cli_opts, &config_loaded);
  const EffectiveLoggingConfig logging = InitGuiLogging(*config, cli_opts, app_data_dir);

  snowrevery::common::SystemEnv::OptimizeProcessFileLimits();
  snowrevery::common::SystemEnv::CheckAndOptimizeInotifyWatches();
  LOG_INFO("[Config] {} persistent config at: {}", config_loaded ? "Successfully loaded" : "Created initial",
           config->config_path());

  const QString db_path = cli_opts.db_path.isEmpty() ? (app_data_dir + "/snowrevery_index.db") : cli_opts.db_path;
  const QString worker_bin = cli_opts.worker_bin.isEmpty()
                                 ? QString::fromStdString(snowrevery::common::AppPaths::FindDefaultWorkerBinary())
                                 : cli_opts.worker_bin;
  const QString dict_dir = cli_opts.dict_dir.isEmpty()
                               ? QString::fromStdString(snowrevery::common::AppPaths::FindDefaultDictDir())
                               : cli_opts.dict_dir;
  config->set_dict_dir(dict_dir.toStdString());

  auto storage_engine = OpenGuiStorageEngine(*config, app_data_dir, db_path, dict_dir);
  if (!storage_engine) {
    return 1;
  }

  auto worker_guard = InitGuiWorkerGuard(*config, app_data_dir, worker_bin, logging);
  auto pipeline = std::make_shared<snowrevery::service::IndexPipeline>(config, worker_guard, storage_engine);
  if (!pipeline->Init()) {
    QMessageBox::critical(nullptr, snowrevery::gui::Tr("err_startup_title"),
                          snowrevery::gui::Tr("err_pipeline_init_msg"));
    return 1;
  }

  pipeline->StartLiveWatch();
  snowrevery::gui::MainWindow main_window(pipeline);
  main_window.show();
  BindSingleInstanceListener(instance_server, &main_window);
  main_window.StartBackgroundInitialIndex();

  const int exit_code = QApplication::exec();
  pipeline->StopLiveWatch();
  worker_guard.reset();
  storage_engine->Close();
  return exit_code;
}
