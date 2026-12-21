#include "../../includes/bridge.h"

#include <libdnf5/advisory/advisory_query.hpp>
#include <libdnf5/base/base.hpp>
#include <libdnf5/base/goal.hpp>
#include <libdnf5/base/transaction_environment.hpp>
#include <libdnf5/base/transaction_group.hpp>
#include <libdnf5/base/transaction_package.hpp>
#include <libdnf5/logger/factory.hpp>
#include <libdnf5/repo/download_callbacks.hpp>
#include <libdnf5/repo/repo_cache.hpp>
#include <libdnf5/repo/repo_callbacks.hpp>
#include <libdnf5/repo/repo_query.hpp>
#include <libdnf5/rpm/package_query.hpp>
#include <libdnf5/rpm/rpm_signature.hpp>
#include <libdnf5/rpm/transaction_callbacks.hpp>
#include <libdnf5/transaction/transaction_history.hpp>
#include <libdnf5/transaction/transaction_item_action.hpp>
#include <libdnf5/utils/format.hpp>

#include <unistd.h>

#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using libdnf5::Option;
using libdnf5::sack::QueryCmp;
using Action = libdnf5::transaction::TransactionItemAction;
using Reason = libdnf5::transaction::TransactionItemReason;

constexpr const char *LOG_FILE = "btd.log";

// A problem to show the user as it is.
class Problem : public std::runtime_error {
    using std::runtime_error::runtime_error;
};

std::vector<std::string> strings(const dnf_strings &list) {
    return {list.v, list.v + list.n};
}

// Numbers downloads and forwards their progress.
class Downloads : public libdnf5::repo::DownloadCallbacks {
  public:
    explicit Downloads(const dnf_ui &ui) : ui(ui) {}

    void *add_new_download(void *, const char *description, double total) override {
        transfers.push_back({transfers.size(), description ? description : "", total, 0});
        return &transfers.back();
    }

    int progress(void *data, double total, double downloaded) override {
        auto &t = *static_cast<Transfer *>(data);
        t.size = total > 0 ? total : t.size;
        t.done = downloaded;
        ui.transfer(ui.arg, t.id, t.name.c_str(), t.size, t.done, DNF_TRANSFER_RUNNING, nullptr);
        return OK;
    }

    int end(void *data, TransferStatus status, const char *msg) override {
        auto &t = *static_cast<Transfer *>(data);
        const auto state = status == TransferStatus::SUCCESSFUL      ? DNF_TRANSFER_DONE
                           : status == TransferStatus::ALREADYEXISTS ? DNF_TRANSFER_CACHED
                                                                     : DNF_TRANSFER_FAILED;
        ui.transfer(ui.arg, t.id, t.name.c_str(), t.size, state == DNF_TRANSFER_DONE ? t.size : t.done, state,
                    state == DNF_TRANSFER_FAILED ? msg : nullptr);
        return OK;
    }

    int mirror_failure(void *data, const char *msg, const char *, const char *) override {
        auto &t = *static_cast<Transfer *>(data);
        ui.transfer(ui.arg, t.id, t.name.c_str(), t.size, t.done, DNF_TRANSFER_RUNNING, msg);
        return OK;
    }

  private:
    struct Transfer {
        size_t id;
        std::string name;
        double size, done;
    };
    const dnf_ui &ui;
    std::deque<Transfer> transfers; // keeps addresses while it grows
};

// Asks before trusting a repository's key.
class Keys : public libdnf5::repo::RepoCallbacks {
  public:
    explicit Keys(const dnf_ui &ui) : ui(ui) {}

    bool repokey_import(const libdnf5::rpm::KeyInfo &info) override {
        const auto users = info.get_user_ids();
        const dnf_key key{
            .id = info.get_key_id().c_str(),
            .user = users.empty() ? "" : users.front().c_str(),
            .fingerprint = info.get_fingerprint().c_str(),
            .url = info.get_url().c_str(),
        };
        return ui.import_key(ui.arg, &key);
    }

  private:
    const dnf_ui &ui;
};

// Follows the rpm transaction.
class Steps : public libdnf5::rpm::TransactionCallbacks {
  public:
    using Item = libdnf5::base::TransactionPackage;

    Steps(const dnf_ui &ui, std::function<std::string()> script_output)
        : ui(ui), script_output(std::move(script_output)) {}

    void verify_progress(uint64_t amount, uint64_t total) override {
        ui.step(ui.arg, DNF_STEP_VERIFY, nullptr, amount, total);
    }
    void transaction_progress(uint64_t amount, uint64_t total) override {
        ui.step(ui.arg, DNF_STEP_PREPARE, nullptr, amount, total);
    }
    void install_progress(const Item &item, uint64_t amount, uint64_t total) override {
        step(DNF_STEP_INSTALL, item, amount, total);
    }
    void install_stop(const Item &item, uint64_t, uint64_t total) override {
        step(DNF_STEP_INSTALL, item, total, total);
    }
    void uninstall_progress(const Item &item, uint64_t amount, uint64_t total) override {
        step(DNF_STEP_REMOVE, item, amount, total);
    }
    void uninstall_stop(const Item &item, uint64_t, uint64_t total) override {
        step(DNF_STEP_REMOVE, item, total, total);
    }
    void script_start(const Item *, libdnf5::rpm::Nevra nevra, ScriptType) override {
        ui.step(ui.arg, DNF_STEP_SCRIPT, to_full_nevra_string(nevra).c_str(), 0, 0);
    }
    void script_stop(const Item *, libdnf5::rpm::Nevra nevra, ScriptType type, uint64_t code) override {
        if (code) { // the package stays installed all the same
            script_failed(nevra, type);
        }
    }
    void script_error(const Item *, libdnf5::rpm::Nevra nevra, ScriptType type, uint64_t) override {
        script_failed(nevra, type);
    }
    void unpack_error(const Item &item) override {
        say(item.get_package().get_nevra() + ": cannot unpack the package");
    }
    void cpio_error(const Item &item) override {
        say(item.get_package().get_nevra() + ": cannot read the package");
    }

  private:
    void step(dnf_step step, const Item &item, uint64_t amount, uint64_t total) {
        ui.step(ui.arg, step, item.get_package().get_nevra().c_str(), amount, total);
    }
    void script_failed(const libdnf5::rpm::Nevra &nevra, ScriptType type) {
        say(to_full_nevra_string(nevra) + ": the " + script_type_to_string(type) + " script failed");
        say(script_output());
    }
    void say(const std::string &text) {
        if (!text.empty()) {
            ui.message(ui.arg, text.c_str());
        }
    }
    const dnf_ui &ui;
    std::function<std::string()> script_output;
};

dnf_change change_of(Action action) {
    switch (action) {
    case Action::UPGRADE:
        return DNF_CHANGE_UPGRADE;
    case Action::DOWNGRADE:
        return DNF_CHANGE_DOWNGRADE;
    case Action::REINSTALL:
        return DNF_CHANGE_REINSTALL;
    case Action::REMOVE:
        return DNF_CHANGE_REMOVE;
    case Action::REPLACED:
        return DNF_CHANGE_REPLACED;
    case Action::REASON_CHANGE:
        return DNF_CHANGE_REASON;
    default:
        return DNF_CHANGE_INSTALL;
    }
}

dnf_reason reason_of(Reason reason) {
    switch (reason) {
    case Reason::USER:
    case Reason::EXTERNAL_USER:
        return DNF_REASON_USER;
    case Reason::DEPENDENCY:
        return DNF_REASON_DEPENDENCY;
    case Reason::WEAK_DEPENDENCY:
        return DNF_REASON_WEAK;
    case Reason::GROUP:
        return DNF_REASON_GROUP;
    case Reason::CLEAN:
        return DNF_REASON_CLEAN;
    default:
        return DNF_REASON_NONE;
    }
}

int64_t transaction_id(const char *text) {
    size_t used = 0;
    int64_t id = 0;
    try {
        id = std::stoll(text, &used);
    } catch (const std::logic_error &) {
        used = 0;
    }
    if (!used || text[used]) {
        throw Problem(std::string("not a transaction id: ") + text);
    }
    return id;
}

} // namespace

struct dnf {
    dnf(const dnf_options &options, const dnf_ui &ui)
        : ui(ui), command_line(options.command_line ? options.command_line : ""), minimal(options.minimal) {
        configure(options);
        base.setup();
        base.get_logger()->add_logger(libdnf5::create_rotating_file_logger(base, LOG_FILE));
        create_repos(options);
        base.notify_repos_configured();
        goal = std::make_unique<libdnf5::Goal>(base);
        goal->set_allow_erasing(options.allow_erasing);
    }

    // Loads the installed packages and the repositories, once.
    void load() {
        if (loaded) {
            return;
        }
        loaded = true;
        using libdnf5::utils::LockAccess;
        using libdnf5::utils::LockBlocking;
        // Only root changes anything, and only root can write to the lock.
        if (geteuid() == 0 && !base.get_config().get_skip_system_repo_lock_option().get_value() &&
            !base.lock_system_repo(LockAccess::WRITE, LockBlocking::NON_BLOCKING)) {
            ui.message(ui.arg, "Waiting for another process that is using the package database...");
            base.lock_system_repo(LockAccess::WRITE, LockBlocking::BLOCKING);
        }
        if (available) {
            base.get_repo_sack()->load_repos();
        } else {
            base.get_repo_sack()->load_repos(libdnf5::repo::Repo::Type::SYSTEM);
        }
        if (!advisory_types.empty() || !advisory_names.empty()) {
            libdnf5::advisory::AdvisoryQuery query(base);
            query.clear();
            for (const auto &type : advisory_types) {
                libdnf5::advisory::AdvisoryQuery some(base);
                some.filter_type(type);
                query |= some;
            }
            for (const auto &name : advisory_names) {
                libdnf5::advisory::AdvisoryQuery some(base);
                some.filter_name(name, QueryCmp::GLOB);
                query |= some;
            }
            settings.set_advisory_filter(query);
        }
    }

    void add(dnf_action action, const char *spec) {
        using libdnf5::transaction::TransactionHistory;
        switch (action) {
        case DNF_INSTALL:
            if (std::string_view path(spec); path.ends_with(".rpm")) {
                files.emplace_back(spec);
            } else {
                goal->add_install(spec, settings);
            }
            break;
        case DNF_REMOVE:
            goal->add_remove(spec, settings);
            break;
        case DNF_UPGRADE:
            load(); // the advisories are in the settings from here on
            if (spec) {
                goal->add_upgrade(spec, settings, minimal);
            } else {
                goal->add_rpm_upgrade(settings, minimal);
            }
            break;
        case DNF_DISTRO_SYNC:
            if (spec) {
                goal->add_rpm_distro_sync(std::string(spec), settings);
            } else {
                goal->add_rpm_distro_sync(settings);
            }
            break;
        case DNF_DOWNGRADE:
            goal->add_downgrade(spec, settings);
            break;
        case DNF_REINSTALL:
            goal->add_reinstall(spec, settings);
            break;
        case DNF_AUTOREMOVE: {
            load();
            libdnf5::rpm::PackageQuery unneeded(base);
            unneeded.filter_installed();
            unneeded.filter_unneeded();
            goal->add_rpm_remove(unneeded, settings);
            break;
        }
        case DNF_MARK_USER:
            goal->add_rpm_reason_change(spec, Reason::USER, "", settings);
            break;
        case DNF_MARK_DEPENDENCY:
            goal->add_rpm_reason_change(spec, Reason::DEPENDENCY, "", settings);
            break;
        case DNF_MARK_WEAK:
            goal->add_rpm_reason_change(spec, Reason::WEAK_DEPENDENCY, "", settings);
            break;
        case DNF_GROUP_INSTALL:
            goal->add_group_install(spec, Reason::USER, settings);
            break;
        case DNF_GROUP_REMOVE:
            goal->add_group_remove(spec, Reason::USER, settings);
            break;
        case DNF_GROUP_UPGRADE:
            goal->add_group_upgrade(spec, settings);
            break;
        case DNF_HISTORY_UNDO:
            goal->add_revert_transactions(past(spec, false), settings);
            break;
        case DNF_HISTORY_REDO:
            goal->add_redo_transaction(past(spec, false).front(), settings);
            break;
        case DNF_HISTORY_ROLLBACK:
            goal->add_revert_transactions(past(spec, true), settings);
            break;
        }
    }

    void resolve(dnf_plan &plan) {
        load();
        if (!files.empty()) {
            for (const auto &[path, package] : base.get_repo_sack()->add_cmdline_packages(files)) {
                goal->add_rpm_install(package, settings);
            }
        }
        transaction.emplace(goal->resolve());
        plan = {};
        for (const auto &text : transaction->get_resolve_logs_as_strings()) {
            problems.push_back(const_cast<char *>(keep(text)));
        }
        plan.problems = {problems.data(), problems.size()};
        plan.failed = transaction->get_problems() != libdnf5::GoalProblem::NO_PROBLEM;

        for (const auto &tp : transaction->get_transaction_packages()) {
            const auto package = tp.get_package();
            if (transaction_item_action_is_inbound(tp.get_action())) {
                plan.inbound += package.get_download_size();
                plan.download += package.is_available_locally() ? 0 : package.get_download_size();
                plan.added += package.get_install_size();
            } else if (transaction_item_action_is_outbound(tp.get_action())) {
                plan.removed += package.get_install_size();
            }
            if (tp.get_action() == Action::REPLACED) {
                continue; // listed under what replaces it
            }
            auto item = describe(package, change_of(tp.get_action()), reason_of(tp.get_reason()));
            item.replaces = replaced.size();
            for (const auto &old : tp.get_replaces()) {
                replaced.push_back(describe(old, DNF_CHANGE_REPLACED, DNF_REASON_NONE));
            }
            item.nreplaces = replaced.size() - item.replaces;
            items.push_back(item);
        }
        for (const auto &tg : transaction->get_transaction_groups()) {
            const auto group = tg.get_group();
            groups.push_back({change_of(tg.get_action()), keep(group.get_groupid()), keep(group.get_name())});
        }
        for (const auto &te : transaction->get_transaction_environments()) {
            const auto env = te.get_environment();
            groups.push_back(
                {change_of(te.get_action()), keep(env.get_environmentid()), keep(env.get_name())});
        }
        for (const auto &list :
             {transaction->get_conflicting_packages(), transaction->get_broken_dependency_packages()}) {
            for (const auto &package : list) {
                skipped.push_back(describe(package, DNF_CHANGE_UPGRADE, DNF_REASON_NONE));
            }
        }
        plan.items = items.data();
        plan.n = items.size();
        plan.replaced = replaced.data();
        plan.nreplaced = replaced.size();
        plan.groups = groups.data();
        plan.ngroups = groups.size();
        plan.skipped = skipped.data();
        plan.nskipped = skipped.size();
    }

    void download() {
        transaction->download();
    }

    void commit() {
        transaction->set_description(command_line);
        if (const auto &comment = base.get_config().get_comment_option(); !comment.empty()) {
            transaction->set_comment(comment.get_value());
        }
        transaction->set_callbacks(
            std::make_unique<Steps>(ui, [this] { return transaction->get_last_script_output(); }));

        const auto result = transaction->run();
        for (const auto &text : transaction->get_gpg_signature_problems()) {
            ui.message(ui.arg, text.c_str());
        }
        for (const auto &text : transaction->get_rpm_messages()) {
            ui.message(ui.arg, text.c_str());
        }
        if (result != libdnf5::base::Transaction::TransactionRunResult::SUCCESS) {
            std::string text = libdnf5::base::Transaction::transaction_result_to_string(result);
            for (const auto &problem : transaction->get_transaction_problems()) {
                text += "\n  - " + problem;
            }
            throw Problem(text);
        }
    }

    void clean(const std::string &what, dnf_clean_stats &stats) {
        using libdnf5::repo::RepoCache;
        libdnf5::repo::RepoCacheRemoveStatistics total;
        std::error_code error;
        const fs::path root = base.get_config().get_cachedir_option().get_value();
        for (const auto &entry : fs::directory_iterator(root, error)) {
            // The cache of a repository is a directory named id-hash.
            if (!entry.is_directory() || entry.is_symlink() ||
                entry.path().filename().string().find('-') == std::string::npos) {
                continue;
            }
            RepoCache cache(base.get_weak_ptr(), entry.path());
            if (what == "all") {
                total += cache.remove_all();
            } else if (what == "packages") {
                total += cache.remove_packages();
            } else if (what == "metadata") {
                total += cache.remove_metadata();
                total += cache.remove_solv_files();
            } else if (what == "dbcache") {
                total += cache.remove_solv_files();
            } else if (what == "expire-cache") {
                cache.write_attribute(RepoCache::ATTRIBUTE_EXPIRED);
            } else {
                throw Problem("cannot clean " + what);
            }
        }
        stats = {total.get_files_removed(), total.get_dirs_removed(), total.get_errors(),
                 total.get_bytes_removed()};
    }

    // Makes a string live as long as the session.
    const char *keep(std::string text) {
        return kept.emplace_back(std::move(text)).c_str();
    }

  private:
    // Options that have to be set before the configuration takes effect.
    void configure(const dnf_options &options) {
        auto &config = base.get_config();
        const auto priority = Option::Priority::COMMANDLINE;
        if (options.installroot) {
            config.get_installroot_option().set(priority, options.installroot);
        }
        for (const auto &setopt : strings(options.setopts)) {
            const auto eq = setopt.find('=');
            if (eq == std::string::npos) {
                throw Problem("--setopt needs option=value: " + setopt);
            }
            const auto key = setopt.substr(0, eq), value = setopt.substr(eq + 1);
            if (const auto dot = key.rfind('.'); dot != std::string::npos) {
                repo_setopts.push_back({key.substr(0, dot), key.substr(dot + 1), value});
            } else {
                config.opt_binds().at(key).new_string(priority, value);
            }
        }
        base.load_config();
        config.get_assumeyes_option().set(priority, options.assume_yes);
        config.get_assumeno_option().set(priority, options.assume_no);
        if (options.skip_broken) {
            config.get_skip_broken_option().set(priority, true);
        }
        if (options.skip_unavailable) {
            config.get_skip_unavailable_option().set(priority, true);
        }
        if (options.download_only) {
            config.get_downloadonly_option().set(priority, true);
        }
        if (options.packages_only) {
            config.get_optional_metadata_types_option().set(priority, std::set<std::string>{});
        }
        if (options.releasever) {
            base.get_vars()->set("releasever", options.releasever, libdnf5::Vars::Priority::COMMANDLINE);
        }
        base.set_download_callbacks(std::make_unique<Downloads>(ui));
        available = options.available;
        advisory_types = strings(options.advisory_types);
        advisory_names = strings(options.advisory_names);
    }

    void each_repo(const std::string &pattern, const std::function<void(libdnf5::repo::Repo &)> &fn) {
        libdnf5::repo::RepoQuery query(base);
        query.filter_id(pattern, QueryCmp::GLOB);
        if (query.empty()) {
            throw Problem("no matching repository for \"" + pattern + "\"");
        }
        for (const auto &repo : query) {
            fn(*repo);
        }
    }

    void create_repos(const dnf_options &options) {
        base.get_repo_sack()->create_repos_from_system_configuration();
        if (options.only_repos.n) {
            for (const auto &repo : libdnf5::repo::RepoQuery(base)) {
                repo->disable();
            }
        }
        for (const auto &pattern : strings(options.only_repos)) {
            each_repo(pattern, [](auto &repo) { repo.enable(); });
        }
        for (const auto &pattern : strings(options.enable_repos)) {
            each_repo(pattern, [](auto &repo) { repo.enable(); });
        }
        for (const auto &pattern : strings(options.disable_repos)) {
            each_repo(pattern, [](auto &repo) { repo.disable(); });
        }
        for (const auto &[pattern, key, value] : repo_setopts) {
            each_repo(pattern, [&](auto &repo) {
                repo.get_config().opt_binds().at(key).new_string(Option::Priority::COMMANDLINE, value);
            });
        }
        libdnf5::repo::RepoQuery enabled(base);
        enabled.filter_enabled(true);
        for (const auto &repo : enabled) {
            repo->set_callbacks(std::make_unique<Keys>(ui));
            if (options.refresh) {
                libdnf5::repo::RepoCache(base.get_weak_ptr(), repo->get_cachedir())
                    .write_attribute(libdnf5::repo::RepoCache::ATTRIBUTE_EXPIRED);
            }
        }
    }

    // The transaction with an id, or every one after it.
    std::vector<libdnf5::transaction::Transaction> past(const char *spec, bool after) {
        const auto id = transaction_id(spec);
        auto history = base.get_transaction_history();
        auto found = history->list_transactions(std::vector<int64_t>{id});
        if (found.empty()) {
            throw Problem("no transaction with id " + std::to_string(id));
        }
        if (after) {
            found = history->list_transactions(id + 1, history->get_latest_transaction().get_id());
            if (found.empty()) {
                throw Problem("nothing changed since transaction " + std::to_string(id));
            }
        }
        return found;
    }

    dnf_item describe(const libdnf5::rpm::Package &package, dnf_change change, dnf_reason reason) {
        const auto from = package.is_installed() ? package.get_from_repo_id() : package.get_repo_id();
        return {
            .change = change,
            .reason = reason,
            .name = keep(package.get_name()),
            .arch = keep(package.get_arch()),
            .evr = keep(package.get_epoch() + ":" + package.get_version() + "-" + package.get_release()),
            .repo = keep(from.empty() ? "<unknown>" : from),
            .size = package.get_install_size(),
            .replaces = 0,
            .nreplaces = 0,
        };
    }

    struct RepoSetopt {
        std::string pattern, key, value;
    };

    dnf_ui ui;
    std::string command_line;
    bool minimal, available = false, loaded = false;
    std::vector<RepoSetopt> repo_setopts;
    std::vector<std::string> advisory_types, advisory_names, files;
    std::deque<std::string> kept;

    libdnf5::Base base;
    libdnf5::GoalJobSettings settings;
    std::unique_ptr<libdnf5::Goal> goal;
    std::optional<libdnf5::base::Transaction> transaction;

    std::vector<dnf_item> items, replaced, skipped;
    std::vector<dnf_group_item> groups;
    std::vector<char *> problems;
};

namespace {

// Runs fn, turning any exception into an error message: none may cross into
// C. The last one is kept here because the session may not exist.
template <typename Fn> const char *guard(Fn &&fn) noexcept {
    static std::string last;
    try {
        fn();
        return nullptr;
    } catch (const Problem &e) {
        last = e.what();
    } catch (const std::exception &e) {
        last = libdnf5::format(e, libdnf5::FormatDetailLevel::Plain);
        while (last.ends_with('\n')) {
            last.pop_back();
        }
    } catch (...) {
        last = "unknown error";
    }
    return last.c_str();
}

const dnf_api api{
    .version = DNF_BRIDGE_VERSION,
    .open = [](const dnf_options *options, const dnf_ui *ui,
               dnf **out) { return guard([&] { *out = new dnf(*options, *ui); }); },
    .close = [](dnf *d) { delete d; },
    .load = [](dnf *d) { return guard([&] { d->load(); }); },
    .add = [](dnf *d, dnf_action action, const char *spec) { return guard([&] { d->add(action, spec); }); },
    .resolve = [](dnf *d, dnf_plan *plan) { return guard([&] { d->resolve(*plan); }); },
    .download = [](dnf *d) { return guard([&] { d->download(); }); },
    .commit = [](dnf *d) { return guard([&] { d->commit(); }); },
    .clean = [](dnf *d, const char *what,
                dnf_clean_stats *stats) { return guard([&] { d->clean(what, *stats); }); },
};

} // namespace

const dnf_api *btd_dnf_api(void) {
    return &api;
}
