// Runs the real mirage server and trades against it with QuickFIX, the FIX engine strategies
// use, in FIX 4.2, 4.4 and 5.0 SP2. QuickFIX checks every message we send against the official
// data dictionaries and answers anything wrong with a session Reject, which fails the test.

#include <quickfix/Application.h>
#include <quickfix/MessageStore.h>
#include <quickfix/Session.h>
#include <quickfix/SessionSettings.h>
#include <quickfix/SocketInitiator.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cassert>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <print>
#include <source_location>
#include <sstream>
#include <string>
#include <vector>

namespace
{

void expect(
    bool ok, std::string_view what, std::source_location where = std::source_location::current())
{
    if (!ok)
    {
        std::println(stderr, "line {}: {}", where.line(), what);
        assert(false);
    }
}

// the mirage binary on a fresh venue pack, on a port the system picks
class Server
{
public:
    Server()
    {
        auto dir = std::filesystem::temp_directory_path() / std::format("mirage-qf-{}", ::getpid());
        std::filesystem::create_directories(dir);
        m_pack = dir / "venue.toml";
        std::ofstream(m_pack) << "[venue]\nname = \"quickfix\"\n"
                                 "[fix]\nport = 0\n"
                                 "[[instrument]]\nid = 1\nsymbol = \"ACME\"\nprice_decimals = 2\n";
        int out[2];
        expect(::pipe(out) == 0, "pipe");
        m_pid = ::fork();
        if (m_pid == 0)
        {
            // dies with the test, so a failed assert never leaves a server running
            ::prctl(PR_SET_PDEATHSIG, SIGTERM);
            ::dup2(out[1], STDOUT_FILENO);
            ::close(out[0]);
            ::execl(MIRAGE_SERVER_PATH, "mirage", m_pack.c_str(), nullptr);
            std::_Exit(127);
        }
        ::close(out[1]);
        m_out = ::fdopen(out[0], "r");
        char line[512];
        while (std::fgets(line, sizeof line, m_out))
        {
            std::string_view text(line);
            if (auto at = text.find("listening on 127.0.0.1:"); at != std::string_view::npos)
            {
                m_port = std::stoi(std::string(text.substr(at + 23)));
                break;
            }
        }
        expect(m_port > 0, "server did not report its port");
    }

    ~Server()
    {
        ::kill(m_pid, SIGINT);
        int status = 0;
        ::waitpid(m_pid, &status, 0);
        std::fclose(m_out);
        std::filesystem::remove_all(m_pack.parent_path());
    }

    auto port() const -> int
    {
        return m_port;
    }

private:
    std::filesystem::path m_pack;
    pid_t m_pid = -1;
    FILE* m_out = nullptr;
    int m_port = 0;
};

struct Received
{
    std::string comp_id;
    std::string type;
    std::map<int, std::string> fields{};

    auto operator[](int tag) const -> std::string
    {
        auto found = fields.find(tag);
        return found == fields.end() ? "<missing>" : found->second;
    }
};

class Client : public FIX::Application
{
public:
    void onCreate(const FIX::SessionID&) override
    {
    }

    void onLogon(const FIX::SessionID& id) override
    {
        std::lock_guard lock(m_mutex);
        m_logged_on.push_back(id.getSenderCompID().getValue());
        m_changed.notify_all();
    }

    void onLogout(const FIX::SessionID&) override
    {
    }

    // QuickFIX rejects what fails its dictionary checks; any Reject means we sent something wrong
    void toAdmin(FIX::Message& message, const FIX::SessionID&) override
    {
        if (message.getHeader().getField(35) == "3")
        {
            std::lock_guard lock(m_mutex);
            m_rejects.push_back(message.toString());
        }
    }

    void toApp(FIX::Message&, const FIX::SessionID&) override
    {
    }
    void fromAdmin(const FIX::Message&, const FIX::SessionID&) override
    {
    }

    void fromApp(const FIX::Message& message, const FIX::SessionID& id) override
    {
        Received received{
            .comp_id = id.getSenderCompID().getValue(),
            .type = message.getHeader().getField(35),
        };
        for (const auto& field : message)
        {
            received.fields[field.getTag()] = field.getString();
        }
        std::lock_guard lock(m_mutex);
        m_received.push_back(std::move(received));
        m_changed.notify_all();
    }

    // waits until `count` application messages have reached `comp_id`, then returns them
    auto wait_for(const std::string& comp_id, std::size_t count) -> std::vector<Received>
    {
        std::unique_lock lock(m_mutex);
        std::vector<Received> mine;
        m_changed.wait_for(
            lock, std::chrono::seconds(5),
            [&]
            {
                mine.clear();
                for (const auto& r : m_received)
                {
                    if (r.comp_id == comp_id)
                    {
                        mine.push_back(r);
                    }
                }
                return mine.size() >= count;
            });
        return mine;
    }

    auto wait_logons(std::size_t count) -> bool
    {
        std::unique_lock lock(m_mutex);
        return m_changed.wait_for(
            lock, std::chrono::seconds(5),
            [&]
            {
                return m_logged_on.size() >= count;
            });
    }

    auto rejects() -> std::vector<std::string>
    {
        std::lock_guard lock(m_mutex);
        return m_rejects;
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_changed;
    std::vector<std::string> m_logged_on;
    std::vector<Received> m_received;
    std::vector<std::string> m_rejects;
};

auto settings_for(std::string_view version, int port) -> std::string
{
    std::string dictionaries;
    std::string begin_string(version);
    if (version == "FIX.5.0SP2")
    {
        begin_string = "FIXT.1.1";
        dictionaries = std::format(
            "TransportDataDictionary={0}/FIXT11.xml\nAppDataDictionary={0}/FIX50SP2.xml\n"
            "DefaultApplVerID=FIX.5.0SP2\n",
            QUICKFIX_SPEC_DIR);
    }
    else
    {
        auto file = version == "FIX.4.2" ? "FIX42.xml" : "FIX44.xml";
        dictionaries = std::format("DataDictionary={}/{}\n", QUICKFIX_SPEC_DIR, file);
    }
    auto session = [&](std::string_view comp_id)
    {
        return std::format("[SESSION]\nBeginString={}\nSenderCompID={}\n", begin_string, comp_id);
    };
    return std::format(
               "[DEFAULT]\nConnectionType=initiator\nTargetCompID=MIRAGE\nSocketConnectHost=127.0."
               "0.1\n"
               "SocketConnectPort={}\nHeartBtInt=30\nReconnectInterval=1\nStartTime=00:00:00\n"
               "EndTime=00:00:00\nResetOnLogon=Y\nUseDataDictionary=Y\n{}",
               port, dictionaries) +
           session("BUYER") + session("SELLER");
}

auto session_id(std::string_view version, const std::string& comp_id) -> FIX::SessionID
{
    return {version == "FIX.5.0SP2" ? "FIXT.1.1" : std::string(version), comp_id, "MIRAGE"};
}

void send(
    std::string_view version, const std::string& comp_id, std::string type,
    std::vector<std::pair<int, std::string>> fields)
{
    FIX::Message message;
    message.getHeader().setField(35, type);
    for (const auto& [tag, value] : fields)
    {
        message.setField(tag, value);
    }
    message.setField(60, FIX::UtcTimeStampField(60).getString());
    FIX::Session::sendToTarget(message, session_id(version, comp_id));
}

void trade(std::string_view version)
{
    std::println("quickfix {}", version);
    Server server;
    Client client;
    std::istringstream text(settings_for(version, server.port()));
    FIX::SessionSettings settings(text);
    FIX::MemoryStoreFactory store;
    FIX::SocketInitiator initiator(client, store, settings);
    initiator.start();
    expect(client.wait_logons(2), "both sessions log on");

    // ExecTransType only exists before 4.3; QuickFIX's 4.2 dictionary requires it on orders too
    std::vector<std::pair<int, std::string>> extra;
    if (version == "FIX.4.2")
    {
        extra = {{21, "1"}};
    }
    auto order = [&](std::string id, std::string side, std::string price, std::string qty)
    {
        std::vector<std::pair<int, std::string>> fields{
            {11, id}, {55, "ACME"}, {54, side}, {38, qty}, {40, "2"}, {44, price}, {59, "0"}};
        fields.insert(fields.end(), extra.begin(), extra.end());
        return fields;
    };

    send(version, "BUYER", "D", order("b1", "1", "125.50", "10"));
    auto buyer = client.wait_for("BUYER", 1);
    expect(buyer.size() == 1 && buyer[0][150] == "0", "buy order acked");

    send(version, "SELLER", "D", order("s1", "2", "125.00", "4"));
    auto seller = client.wait_for("SELLER", 2);
    buyer = client.wait_for("BUYER", 2);
    expect(seller.size() == 2 && seller[1][39] == "2", "seller filled");
    expect(seller[1][31] == "125.50", "trade at the resting price");
    expect(buyer.size() == 2 && buyer[1][39] == "1" && buyer[1][151] == "6", "buyer partly filled");
    auto fill_type = version == "FIX.4.2" ? "1" : "F";
    expect(buyer[1][150] == fill_type, "fill ExecType matches the version");

    send(
        version, "BUYER", "G",
        {{11, "b2"}, {41, "b1"}, {55, "ACME"}, {54, "1"}, {38, "8"}, {40, "2"}, {44, "125.50"}});
    buyer = client.wait_for("BUYER", 3);
    expect(buyer.size() == 3 && buyer[2][150] == "5" && buyer[2][41] == "b1", "replace answered");

    send(version, "BUYER", "F", {{11, "b3"}, {41, "b2"}, {55, "ACME"}, {54, "1"}, {38, "8"}});
    buyer = client.wait_for("BUYER", 4);
    expect(buyer.size() == 4 && buyer[3][150] == "4", "cancel answered");

    send(version, "BUYER", "F", {{11, "b4"}, {41, "nope"}, {55, "ACME"}, {54, "1"}, {38, "1"}});
    buyer = client.wait_for("BUYER", 5);
    expect(buyer.size() == 5 && buyer[4].type == "9", "unknown order gets a cancel reject");

    initiator.stop();
    for (const auto& reject : client.rejects())
    {
        std::println(stderr, "QuickFIX rejected: {}", reject);
    }
    expect(client.rejects().empty(), "QuickFIX accepted every message");
}

}  // namespace

int main()
{
    trade("FIX.4.2");
    trade("FIX.4.4");
    trade("FIX.5.0SP2");
    std::println("quickfix tests passed");
}
