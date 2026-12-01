// SPDX-License-Identifier: GPL-3.0-or-later
// AI agent access: the agent tools on signals, the MCP protocol, the sigdigger-mcp bridge (to a running server and
// headless), MCP over HTTP, action approval and the in-app chat against mock model providers.

#include "SignalGen.h"

#include "agent/AgentServer.h"
#include "agent/AgentTools.h"
#include "agent/ChatAgent.h"
#include "agent/McpHttpServer.h"
#include "agent/McpServer.h"
#include "core/SignalSource.h"
#include "tools/BuiltinTools.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUuid>

#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace sd;
using namespace sd::agent;

namespace {

constexpr int kTools = 17;   ///< standard agent tools
constexpr int kActions = 8;  ///< of which change something

/// 1 MS/s: a tone at -250 kHz always on, QPSK at 50 kBd (RRC 0.35) on +100 kHz in 20 ms bursts every 50 ms, noise.
std::vector<cf> testSignal() {
    const std::size_t n = 400000;
    std::vector<cf> x = test::tone(n, -0.25, 0.05);
    const auto qpsk = test::linearModulation(makeConstellation(Modulation::QPSK), test::randomSymbols(n / 20 + 20, 4), 20, 0.35, 0.1);
    for (std::size_t i = 0; i < n; ++i) {
        if (i % 50000 < 20000) x[i] += 0.3f * qpsk[i];
    }
    test::addNoise(x, 25.0);
    return x;
}

std::shared_ptr<const SignalSource> testSource() {
    static const auto src = std::make_shared<MemorySignal>(testSignal(), "test");
    return src;
}

class ToolList : public ToolSink {
public:
    void add(std::unique_ptr<ITool> t) override { tools.push_back(std::move(t)); }
    std::vector<std::unique_ptr<ITool>> tools;
};

class FakeWorkspace : public Workspace {
public:
    FakeWorkspace() { registerBuiltinTools(m_tools); }
    std::vector<TabSnapshot> tabs() const override { return m_tabs; }
    std::vector<const ITool*> analysisTools() const override {
        std::vector<const ITool*> out;
        for (const auto& t : m_tools.tools) out.push_back(t.get());
        return out;
    }
    DataPolicy policy() const override { return m_policy; }

    std::vector<TabSnapshot> m_tabs;
    DataPolicy m_policy;
    ToolList m_tools;
};

TabSnapshot tab(int id, std::shared_ptr<const SignalSource> src, bool current) {
    TabSnapshot t;
    t.id = id;
    t.title = QStringLiteral("tab%1").arg(id);
    t.source = std::move(src);
    t.info = SignalInfo{1e6, 433.92e6, true};
    t.viewStart = 0;
    t.viewLength = static_cast<double>(t.source->sampleCount());
    t.current = current;
    return t;
}

CallResult call(const QString& name, const QJsonObject& args, Workspace& ws) {
    auto p = prepareCall(name, args, ws);
    if (auto* r = std::get_if<CallResult>(&p)) return *r;
    if (std::holds_alternative<ActionRequest>(p)) return {QStringLiteral("action"), true, {}};
    JobControl control;
    return std::get<CallJob>(p)(control);
}

bool has(const CallResult& r, const char* text) {
    return r.text.contains(QLatin1String(text));
}

} // namespace

TEST_CASE("Agent tools describe signals and respect the data policy", "[agent]") {
    FakeWorkspace ws;
    CHECK(call("list_tabs", {}, ws).text.contains("No signal"));
    CHECK(call("spectrum", {}, ws).isError);
    ws.m_tabs.push_back(tab(1, testSource(), true));
    ws.m_tabs.push_back(tab(2, std::make_shared<MemorySignal>(test::tone(1000, 0.1)), false));

    CallResult r = call("list_tabs", {}, ws);
    INFO(r.text.toStdString());
    CHECK(has(r, "tab 1 (current) \"tab1\": 400000 samples"));
    CHECK(has(r, "433.92 MHz"));
    CHECK(has(r, "tab 2 \"tab2\""));
    CHECK(call("tab_summary", {{"tab", 7}}, ws).isError);
    CHECK(has(call("tab_summary", {{"tab", 2}}, ws), "1000 samples"));

    SECTION("spectrum finds the tone and the QPSK signal") {
        r = call("spectrum", {{"bins", 16}}, ws);
        INFO(r.text.toStdString());
        CHECK_FALSE(r.isError);
        CHECK(has(r, "Strongest bin"));
        CHECK(has(r, "at -250 kHz"));
        CHECK(has(r, "RF 433.67"));
        // The QPSK signal: about 67.5 kHz wide (50 kBd x 1.35) around +100 kHz.
        bool qpsk = false;
        for (const QString& line : r.text.split('\n')) {
            if (line.contains("width") && line.contains("center 99") ) qpsk = true;
            if (line.contains("width") && line.contains("center 100")) qpsk = true;
            if (line.contains("width") && line.contains("center 101")) qpsk = true;
        }
        CHECK(qpsk);
        CHECK(has(r, "Coarse spectrum"));
        r = call("spectrum", {{"freq_low", 0}, {"freq_high", "200k"}}, ws);
        CHECK_FALSE(has(r, "at -250 kHz\n  ")); // the tone is outside the listed range
    }
    SECTION("statistics and bursts show when the signal is on") {
        r = call("signal_statistics", {{"blocks", 40}}, ws); // 10 ms parts: bursts are 20 ms of every 50
        INFO(r.text.toStdString());
        CHECK(has(r, "Mean power"));
        CHECK(has(r, "Power profile"));
        CHECK(has(r, "bursts, gaps or fading"));
        r = call("find_bursts", {{"threshold_db", 3}}, ws);
        INFO(r.text.toStdString());
        CHECK(has(r, ": 8 bursts"));
        CHECK(has(r, "start-to-start: median 50 ms"));
        r = call("signal_statistics", {{"start_time", 0.025}, {"duration", "20m"}}, ws);
        CHECK(has(r, "samples 25000-44999"));
    }
    SECTION("raw samples follow the policy") {
        r = call("read_samples", {{"start", 10}, {"length", 4}}, ws);
        INFO(r.text.toStdString());
        CHECK_FALSE(r.isError);
        CHECK(has(r, "\n10: "));
        CHECK(has(r, "\n13: "));
        CHECK(call("read_samples", {}, ws).isError); // no range given
        CHECK(has(call("read_samples", {{"start", 0}, {"length", 5000}}, ws), "at most 4096"));
        CHECK_FALSE(call("read_samples", {{"start", 0}, {"length", 5000}, {"step", 10}}, ws).isError);
        CHECK(has(call("read_samples", {{"start", 0}, {"length", 2}, {"format", "polar"}}, ws), "magnitude dBFS"));
        ws.m_policy.level = DataPolicy::Level::StatisticsOnly;
        CHECK(has(call("read_samples", {{"start", 0}, {"length", 4}}, ws), "statistics only"));
        CHECK_FALSE(call("spectrum", {}, ws).isError); // statistics still work
        ws.m_policy.level = DataPolicy::Level::Limited;
        ws.m_policy.selectionOnly = true;
        CHECK(has(call("read_samples", {{"start", 0}, {"length", 4}}, ws), "nothing is selected"));
        ws.m_tabs[0].hasSelection = true;
        ws.m_tabs[0].selectionStart = 100;
        ws.m_tabs[0].selectionEnd = 200;
        CHECK(call("read_samples", {{"start", 0}, {"length", 4}}, ws).isError);
        CHECK_FALSE(call("read_samples", {{"selection", true}}, ws).isError);
    }
    SECTION("analysis tools run with JSON parameters, the band and SI numbers") {
        r = call("list_analysis_tools", {{"query", "symbol"}}, ws);
        CHECK(has(r, "analysis.symbolrate"));
        r = call("list_analysis_tools", {{"tool", "demod.psk"}}, ws);
        CHECK(has(r, "rate (number)"));
        CHECK(has(r, "measured symbol rate"));
        CHECK(call("run_analysis_tool", {{"tool", "no.such"}}, ws).isError);
        CHECK(has(call("run_analysis_tool", {{"tool", "analysis.params"}, {"params", QJsonObject{{"bogus", 1}}}}, ws), "Unknown parameter"));

        // Symbol rate of the QPSK bursts: one burst, its band.
        r = call("run_analysis_tool", {{"tool", "analysis.symbolrate"}, {"start", 0}, {"length", 20000},
                                       {"band_low", "60k"}, {"band_high", "140k"}}, ws);
        INFO(r.text.toStdString());
        CHECK_FALSE(r.isError);
        CHECK(has(r, "band 60 kHz .. 140 kHz"));
        CHECK(has(r, "Measured: "));
        CHECK((has(r, "symbol_rate = 4999") || has(r, "symbol_rate = 5000"))); // 50 kBd

        // Demodulate: bits arrive with a preview (policy: limited).
        r = call("run_analysis_tool", {{"tool", "demod.psk"}, {"start", 0}, {"length", 20000}, {"band_low", "60k"},
                                       {"band_high", "140k"}, {"params", QJsonObject{{"mod", "QPSK"}, {"rate", "50k"}, {"carrier", "100k"}}}}, ws);
        INFO(r.text.toStdString());
        CHECK_FALSE(r.isError);
        CHECK(has(r, "Bits: "));
        CHECK(has(r, "First 256 bits (hex)"));
        CHECK(has(r, "Output signal"));
        ws.m_policy.level = DataPolicy::Level::StatisticsOnly;
        ws.m_policy.allowToolReports = false;
        r = call("run_analysis_tool", {{"tool", "analysis.params"}, {"view", true}}, ws);
        CHECK(has(r, "hidden by the user's data policy"));
        CHECK(has(r, "Measured")); // measurements are statistics
    }
    SECTION("bits of a demodulated tab") {
        CHECK(has(call("read_bits", {}, ws), "no demodulated bits"));
        auto bits = std::make_shared<BitBuffer>();
        for (int i = 0; i < 64; ++i) bits->push(i % 3 == 0);
        ws.m_tabs[0].bits = bits;
        r = call("read_bits", {{"length", 16}, {"format", "binary"}}, ws);
        CHECK(has(r, "10010010 01001001"));
        CHECK(has(call("read_bits", {{"length", 8}}, ws), "92"));
        ws.m_policy.level = DataPolicy::Level::StatisticsOnly;
        CHECK(call("read_bits", {}, ws).isError);
    }
    SECTION("actions go to the workspace") {
        auto p = prepareCall("select", {{"start", 0}, {"length", 10}}, ws);
        REQUIRE(std::holds_alternative<CallResult>(p)); // the fake workspace offers no actions
        CHECK(std::get<CallResult>(p).isError);
        CHECK(isActionTool("annotate"));
        CHECK_FALSE(isActionTool("spectrum"));
    }
}

TEST_CASE("MCP protocol: initialize, list, call, errors", "[agent][mcp]") {
    std::vector<QJsonObject> sent;
    std::vector<QJsonObject> calls;
    QJsonValue cancelled;
    McpServer mcp(QStringLiteral("sigdigger"), [&](const QJsonObject& m) { sent.push_back(m); },
                  [&](const QJsonObject& r) { calls.push_back(r); }, [&](const QJsonValue& id) { cancelled = id; });
    mcp.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18"}})");
    REQUIRE(sent.size() == 1);
    CHECK(sent[0]["result"].toObject()["protocolVersion"].toString() == "2025-06-18");
    CHECK(sent[0]["result"].toObject()["capabilities"].toObject().contains("tools"));
    CHECK(sent[0]["result"].toObject()["instructions"].toString().contains("IQ signal analyzer"));
    mcp.handleLine(R"({"jsonrpc":"2.0","id":2,"method":"initialize","params":{"protocolVersion":"1999-01-01"}})");
    CHECK(sent[1]["result"].toObject()["protocolVersion"].toString() == McpServer::protocolVersions().front());
    mcp.handleLine(R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
    CHECK(sent.size() == 2);
    mcp.handleLine(R"({"jsonrpc":"2.0","id":"a","method":"tools/list"})");
    const QJsonArray tools = sent[2]["result"].toObject()["tools"].toArray();
    CHECK(tools.size() == kTools);
    int actions = 0;
    for (const QJsonValue& t : tools) actions += t["annotations"].toObject()["readOnlyHint"].toBool() ? 0 : 1;
    CHECK(actions == kActions);
    for (const QJsonValue& t : tools) {
        CHECK(t["inputSchema"].toObject()["type"].toString() == "object");
        CHECK_FALSE(t["description"].toString().isEmpty());
    }
    mcp.handleLine(R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"list_tabs","arguments":{}}})");
    CHECK(calls.size() == 1);
    mcp.handleLine(R"({"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":3}})");
    CHECK(cancelled.toInt() == 3);
    mcp.handleLine(R"({"jsonrpc":"2.0","id":4,"method":"bogus"})");
    CHECK(sent.back()["error"].toObject()["code"].toInt() == -32601);
    mcp.handleLine("not json");
    CHECK(sent.back()["error"].toObject()["code"].toInt() == -32700);
    mcp.handleLine(R"({"jsonrpc":"2.0","id":5,"method":"ping"})");
    CHECK(sent.back()["result"].isObject());
}

namespace {
/// Drives sigdigger-mcp over stdin/stdout like an AI client.
struct BridgeClient {
    QProcess process;
    QByteArray buffer;
    explicit BridgeClient(const QString& socket, const QStringList& args = {}) {
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("SIGDIGGER_MCP_SOCKET", socket);
        process.setProcessEnvironment(env);
        process.start(QStringLiteral(SIGDIGGER_MCP_BRIDGE), args);
        REQUIRE(process.waitForStarted(5000));
    }
    ~BridgeClient() {
        process.closeWriteChannel();
        if (!process.waitForFinished(3000)) process.kill();
    }
    void send(const QJsonObject& m) { process.write(QJsonDocument(m).toJson(QJsonDocument::Compact) + '\n'); }
    /// The response to request `id` (skips notifications).
    QJsonObject response(int id, int timeoutMs = 20000) {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < timeoutMs) {
            qsizetype nl;
            while ((nl = buffer.indexOf('\n')) >= 0) {
                const QJsonObject m = QJsonDocument::fromJson(buffer.left(nl)).object();
                buffer.remove(0, nl + 1);
                if (m.value("id").toInt(-1) == id) return m;
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            process.waitForReadyRead(20);
            buffer += process.readAllStandardOutput();
        }
        return {};
    }
    QString callText(int id, const QString& name, const QJsonObject& args, bool* isError = nullptr) {
        send({{"jsonrpc", "2.0"}, {"id", id}, {"method", "tools/call"}, {"params", QJsonObject{{"name", name}, {"arguments", args}}}});
        const QJsonObject r = response(id).value("result").toObject();
        if (isError) *isError = r.value("isError").toBool();
        return r.value("content").toArray().at(0).toObject().value("text").toString();
    }
};

QString uniqueSocket() {
    return QStringLiteral("sigdigger-test-") + QUuid::createUuid().toString(QUuid::Id128).left(12);
}
} // namespace

TEST_CASE("sigdigger-mcp bridge forwards tool calls to the running application", "[agent][bridge]") {
    const QString socket = uniqueSocket();
    qputenv("SIGDIGGER_MCP_SOCKET", socket.toUtf8());
    FakeWorkspace ws;
    ws.m_tabs.push_back(tab(1, testSource(), true));
    AgentServer server(ws);
    int started = 0, finished = 0;
    QObject::connect(&server, &AgentServer::callStarted, [&] { ++started; });
    QObject::connect(&server, &AgentServer::callFinished, [&] { ++finished; });

    BridgeClient client(socket);
    client.send({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
                 {"params", QJsonObject{{"protocolVersion", "2025-06-18"}, {"capabilities", QJsonObject{}}}}});
    CHECK(client.response(1)["result"].toObject()["serverInfo"].toObject()["name"].toString() == "sigdigger");
    client.send({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}});

    // Not serving yet: a clear error, not a hang.
    bool isError = false;
    QString text = client.callText(2, "list_tabs", {}, &isError);
    CHECK(isError);
    CHECK(text.contains(QLatin1String("not running")));

    QString error;
    REQUIRE(server.start(&error));
    text = client.callText(3, "list_tabs", {}, &isError);
    INFO(text.toStdString());
    CHECK_FALSE(isError);
    CHECK(text.contains(QLatin1String("tab 1 (current)")));
    text = client.callText(4, "spectrum", {{"bins", 0}}, &isError);
    CHECK_FALSE(isError);
    CHECK(text.contains(QLatin1String("at -250 kHz")));
    CHECK(server.clientCount() == 1);
    CHECK(started == 2);
    CHECK(finished == 2);

    // A second application cannot take the socket over.
    AgentServer other(ws);
    CHECK_FALSE(other.start(&error));
    CHECK_FALSE(error.isEmpty());

    server.stop();
    text = client.callText(5, "list_tabs", {}, &isError);
    CHECK(isError);
}

namespace {
/// A workspace with one action ("set_view") that computes on a worker thread and waits for approval.
class ActionWorkspace : public FakeWorkspace {
public:
    std::variant<CallResult, ActionRequest> prepareAction(const QString& name, const QJsonObject& args) override {
        if (name != QLatin1String("set_view")) return CallResult{QStringLiteral("no"), true, {}};
        ActionRequest r;
        r.kind = ActionKind::View;
        const int start = args.value("start").toInt();
        r.title = QStringLiteral("Show from %1").arg(start);
        r.compute = [start](JobControl&) -> std::any { return start * 2; };
        r.apply = [this](std::any& v) {
            applied = std::any_cast<int>(v);
            return CallResult{QStringLiteral("start doubled: %1").arg(applied), false, QStringLiteral("ok")};
        };
        return r;
    }
    void requestApproval(int callId, const ActionRequest& request, std::function<void(bool, QString)> answer) override {
        titles.push_back(request.title);
        pending[callId] = std::move(answer);
    }
    void withdrawApproval(int callId) override {
        pending.erase(callId);
        ++withdrawn;
    }
    void answer(bool yes) {
        auto it = pending.begin();
        auto a = std::move(it->second);
        pending.erase(it);
        a(yes, yes ? QString() : QStringLiteral("not now"));
    }
    std::map<int, std::function<void(bool, QString)>> pending;
    QStringList titles;
    int applied = 0;
    int withdrawn = 0;
};
} // namespace

TEST_CASE("Agent actions wait for the user's approval", "[agent][bridge][actions]") {
    const QString socket = uniqueSocket();
    qputenv("SIGDIGGER_MCP_SOCKET", socket.toUtf8());
    ActionWorkspace ws;
    ws.m_tabs.push_back(tab(1, testSource(), true));
    AgentServer server(ws);
    REQUIRE(server.start());
    BridgeClient client(socket);
    client.send({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"}, {"params", QJsonObject{}}});
    client.response(1);

    auto ask = [&](int id, int start) {
        client.send({{"jsonrpc", "2.0"}, {"id", id}, {"method", "tools/call"},
                     {"params", QJsonObject{{"name", "set_view"}, {"arguments", QJsonObject{{"start", start}}}}}});
        QElapsedTimer t;
        t.start();
        while (ws.pending.empty() && t.elapsed() < 5000) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        REQUIRE(ws.pending.size() == 1);
    };
    // Approved: computed on a worker thread, then applied.
    ask(2, 21);
    CHECK(ws.titles.front() == "Show from 21");
    ws.answer(true);
    QJsonObject r = client.response(2).value("result").toObject();
    CHECK_FALSE(r.value("isError").toBool());
    CHECK(r.value("content").toArray().at(0).toObject().value("text").toString() == "start doubled: 42");
    CHECK(ws.applied == 42);

    // Declined.
    ask(3, 5);
    ws.answer(false);
    r = client.response(3).value("result").toObject();
    CHECK(r.value("isError").toBool());
    CHECK(r.value("content").toArray().at(0).toObject().value("text").toString().contains("not now"));
    CHECK(ws.applied == 42);

    // Cancelled by the client while waiting: the request is withdrawn.
    ask(4, 7);
    client.send({{"jsonrpc", "2.0"}, {"method", "notifications/cancelled"}, {"params", QJsonObject{{"requestId", 4}}}});
    r = client.response(4).value("result").toObject();
    CHECK(r.value("isError").toBool());
    CHECK(ws.withdrawn == 1);
    CHECK(ws.pending.empty());
}

namespace {
struct HttpReply {
    int status = 0;
    QJsonObject json;
    QByteArray session;
};
HttpReply post(QNetworkAccessManager& net, const QString& url, const QJsonObject& body, const QByteArray& token,
               const QByteArray& session = {}, const QByteArray& origin = {}, const QByteArray& verb = "POST") {
    QNetworkRequest req{QUrl(url)};
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    req.setRawHeader("Accept", "application/json, text/event-stream");
    if (!token.isEmpty()) req.setRawHeader("Authorization", "Bearer " + token);
    if (!session.isEmpty()) req.setRawHeader("Mcp-Session-Id", session);
    if (!origin.isEmpty()) req.setRawHeader("Origin", origin);
    QNetworkReply* r = verb == "POST" ? net.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact)) : net.sendCustomRequest(req, verb);
    QElapsedTimer t;
    t.start();
    while (!r->isFinished() && t.elapsed() < 20000) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    HttpReply out;
    out.status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    out.json = QJsonDocument::fromJson(r->readAll()).object();
    out.session = r->rawHeader("Mcp-Session-Id");
    r->deleteLater();
    return out;
}
} // namespace

TEST_CASE("MCP over HTTP: token, origin, sessions, tool calls", "[agent][http]") {
    FakeWorkspace ws;
    ws.m_tabs.push_back(tab(1, testSource(), true));
    AgentServer server(ws);
    const QString token = McpHttpServer::newToken();
    QString error;
    REQUIRE(server.http()->start(0, false, token, &error));
    const QString url = QStringLiteral("http://127.0.0.1:%1/mcp").arg(server.http()->port());
    QNetworkAccessManager net;
    net.setProxy(QNetworkProxy::NoProxy);
    const QByteArray tk = token.toLatin1();
    const QJsonObject init{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"}, {"params", QJsonObject{{"protocolVersion", "2025-06-18"}}}};

    CHECK(post(net, url, init, {}).status == 401);
    CHECK(post(net, url, init, "wrong-token-wrong-token").status == 401);
    CHECK(post(net, url, init, tk, {}, "http://evil.example.com").status == 403);
    CHECK(post(net, QStringLiteral("http://127.0.0.1:%1/other").arg(server.http()->port()), init, tk).status == 404);

    const HttpReply r = post(net, url, init, tk, {}, "http://localhost:3000");
    REQUIRE(r.status == 200);
    CHECK(r.json["result"].toObject()["serverInfo"].toObject()["name"].toString() == "sigdigger");
    REQUIRE_FALSE(r.session.isEmpty());
    CHECK(server.clientCount() == 1);

    CHECK(post(net, url, {{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}, tk, r.session).status == 202);
    const HttpReply list = post(net, url, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}}, tk, r.session);
    CHECK(list.json["result"].toObject()["tools"].toArray().size() == kTools);
    const HttpReply call = post(net, url,
                                {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "tools/call"},
                                 {"params", QJsonObject{{"name", "find_bursts"}, {"arguments", QJsonObject{{"threshold_db", 3}}}}}},
                                tk, r.session);
    REQUIRE(call.status == 200);
    INFO(QJsonDocument(call.json).toJson().toStdString());
    CHECK(call.json["result"].toObject()["content"].toArray().at(0).toObject()["text"].toString().contains(": 8 bursts"));
    CHECK(post(net, url, {{"jsonrpc", "2.0"}, {"id", 4}, {"method", "tools/list"}}, tk, "no-such-session").status == 404);
    CHECK(post(net, url, {}, tk, r.session, {}, "GET").status == 405);
    CHECK(post(net, url, {}, tk, r.session, {}, "DELETE").status == 200);
    CHECK(server.clientCount() == 0);
    server.http()->stop();
    CHECK_FALSE(server.http()->isListening());
}

TEST_CASE("Headless mode: agents open signal files and work without the window", "[agent][headless]") {
    QTemporaryDir dir;
    {
        const auto x = testSignal();
        QFile f(dir.filePath("capture.dat"));
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write(reinterpret_cast<const char*>(x.data()), static_cast<qint64>(x.size() * sizeof(cf)));
    }
    QTemporaryDir outside;
    {
        QFile f(outside.filePath("secret.cf32"));
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write("secretsecret1234");
    }
    {
        BridgeClient c(QStringLiteral("unused"), {"--headless", "--root", dir.path(), "--policy", "stats"});
        c.send({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"}, {"params", QJsonObject{}}});
        CHECK(c.response(1)["result"].toObject()["serverInfo"].toObject()["name"].toString() == "sigdigger");
        c.send({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}});
        CHECK(c.response(2)["result"].toObject()["tools"].toArray().size() == kTools + 2);
        bool err = false;
        // A raw file: the agent gives its format, rate and frequency.
        QString t = c.callText(3, "open_file", {{"path", "capture.dat"}, {"format", "cf32"}, {"sample_rate", "1M"}, {"center_frequency", "433.92M"}}, &err);
        INFO(t.toStdString());
        CHECK_FALSE(err);
        CHECK(t.contains("Opened tab 1"));
        CHECK(t.contains("400000 samples"));
        CHECK(t.contains("433.92 MHz"));
        CHECK(c.callText(4, "open_file", {{"path", outside.filePath("secret.cf32")}}, &err).contains("outside"));
        CHECK(err);
        CHECK(c.callText(5, "open_file", {{"path", "../" + QFileInfo(outside.path()).fileName() + "/secret.cf32"}}, &err).contains("outside"));
        CHECK(c.callText(6, "open_file", {{"path", "capture.dat"}, {"format", "nonsense"}}, &err).contains("Unknown format"));
        t = c.callText(7, "spectrum", {{"bins", 0}}, &err);
        CHECK(t.contains("RF 433.67"));
        c.callText(8, "read_samples", {{"start", 0}, {"length", 8}}, &err);
        CHECK(err); // statistics-only policy
        t = c.callText(9, "select", {{"start_time", 0}, {"duration", 0.02}, {"band_low", "60k"}, {"band_high", "140k"}}, &err);
        CHECK_FALSE(err); // view actions are allowed by default
        t = c.callText(10, "tab_summary", {}, &err);
        CHECK(t.contains("Band: 60 kHz .. 140 kHz"));
        t = c.callText(11, "run_analysis_tool", {{"tool", "analysis.symbolrate"}, {"selection", true}}, &err);
        INFO(t.toStdString());
        CHECK((t.contains("symbol_rate = 4999") || t.contains("symbol_rate = 5000")));
        t = c.callText(12, "open_tool_output", {{"tool", "filter.channel"}}, &err);
        CHECK(err); // creating tabs needs --allow create
        CHECK(t.contains("--allow"));
        // Answers still arrive when the client closes its input right after asking.
        c.send({{"jsonrpc", "2.0"}, {"id", 13}, {"method", "tools/call"},
                {"params", QJsonObject{{"name", "find_bursts"}, {"arguments", QJsonObject{{"threshold_db", 3}}}}}});
        c.process.closeWriteChannel();
        CHECK(c.response(13)["result"].toObject()["content"].toArray().at(0).toObject()["text"].toString().contains(": 8 bursts"));
    }
    {
        BridgeClient c(QStringLiteral("unused"), {"--headless", "--root", dir.path(), "--allow", "view,create"});
        c.send({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"}, {"params", QJsonObject{}}});
        c.response(1);
        bool err = false;
        QString t = c.callText(2, "open_file", {{"path", "capture.dat"}, {"format", "cf32"}, {"sample_rate", 1e6}}, &err);
        CHECK_FALSE(err);
        t = c.callText(3, "open_tool_output", {{"tool", "demod.psk"}, {"start", 0}, {"length", 20000}, {"band_low", "60k"}, {"band_high", "140k"},
                                               {"params", QJsonObject{{"mod", "QPSK"}, {"rate", "50k"}, {"carrier", "100k"}}}}, &err);
        INFO(t.toStdString());
        CHECK_FALSE(err);
        CHECK(t.contains("Opened tab 2"));
        CHECK(t.contains("bits"));
        t = c.callText(4, "list_tabs", {}, &err);
        CHECK(t.contains("tab 2 (current)"));
        CHECK(t.contains("by an AI agent"));
        t = c.callText(5, "read_bits", {{"length", 32}}, &err);
        CHECK_FALSE(err);
        t = c.callText(6, "add_python_tool", {{"name", "x"}, {"code", "x = 1"}}, &err);
        CHECK(err);
    }
    {
        QProcess bad;
        bad.start(QStringLiteral(SIGDIGGER_MCP_BRIDGE), {"--headless", "--policy", "lots"});
        REQUIRE(bad.waitForFinished(5000));
        CHECK(bad.exitCode() == 2);
    }
}

namespace {
/// A model provider that answers with canned JSON bodies and records what it was sent.
struct MockProvider {
    QTcpServer server;
    std::vector<QByteArray> replies;
    std::vector<std::pair<std::map<QByteArray, QByteArray>, QJsonObject>> requests; ///< headers (lower-case), body
    std::size_t next = 0;
    MockProvider() {
        REQUIRE(server.listen(QHostAddress::LocalHost));
        QObject::connect(&server, &QTcpServer::newConnection, [this] {
            QTcpSocket* s = server.nextPendingConnection();
            auto buf = std::make_shared<QByteArray>();
            QObject::connect(s, &QTcpSocket::readyRead, [this, s, buf] {
                *buf += s->readAll();
                const qsizetype end = buf->indexOf("\r\n\r\n");
                if (end < 0) return;
                std::map<QByteArray, QByteArray> headers;
                for (const QByteArray& l : buf->left(end).split('\n')) {
                    const qsizetype c = l.indexOf(':');
                    if (c > 0) headers[l.left(c).trimmed().toLower()] = l.mid(c + 1).trimmed();
                }
                const qsizetype len = headers["content-length"].toLongLong();
                if (buf->size() < end + 4 + len) return;
                requests.push_back({headers, QJsonDocument::fromJson(buf->mid(end + 4, len)).object()});
                const QByteArray body = next < replies.size() ? replies[next++] : QByteArray(R"({"error":{"message":"no more"}})");
                s->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size()) +
                         "\r\nConnection: close\r\n\r\n" + body);
                s->disconnectFromHost();
            });
        });
    }
    QString url() const { return QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()); }
};

struct ChatLog {
    QStringList texts, tools, notices, errors;
    void connect(ChatAgent& a) {
        QObject::connect(&a, &ChatAgent::assistantText, [this](const QString& t) { texts << t; });
        QObject::connect(&a, &ChatAgent::toolResult, [this](const QString& n, const QString& s, bool e) { tools << n + (e ? "!" : ":") + s; });
        QObject::connect(&a, &ChatAgent::notice, [this](const QString& t) { notices << t; });
        QObject::connect(&a, &ChatAgent::failed, [this](const QString& t) { errors << t; });
    }
};

void waitIdle(ChatAgent& a) {
    QElapsedTimer t;
    t.start();
    while (a.busy() && t.elapsed() < 20000) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
}
} // namespace

TEST_CASE("Chat with an Anthropic model runs the tools", "[agent][chat]") {
    qputenv("no_proxy", "127.0.0.1,localhost");
    FakeWorkspace ws;
    ws.m_tabs.push_back(tab(1, testSource(), true));
    AgentServer server(ws);
    MockProvider mock;
    mock.replies = {
        R"({"stop_reason":"tool_use","content":[{"type":"thinking","thinking":"","signature":"sig"},{"type":"text","text":"Let me look."},{"type":"tool_use","id":"t1","name":"list_tabs","input":{}},{"type":"tool_use","id":"t2","name":"spectrum","input":{"bins":0}}]})",
        R"({"stop_reason":"end_turn","content":[{"type":"text","text":"A tone at -250 kHz and QPSK bursts at +100 kHz: see samples 0-19999."}]})",
        R"({"stop_reason":"refusal","stop_details":{"type":"refusal","category":"cyber"},"content":[]})",
    };
    ChatAgent chat(server);
    ChatSettings s;
    s.baseUrl = mock.url();
    s.apiKey = "test-key";
    chat.setSettings(s);
    ChatLog log;
    log.connect(chat);
    chat.send("What is in this recording?");
    waitIdle(chat);
    INFO(log.errors.join("\n").toStdString());
    REQUIRE(mock.requests.size() == 2);
    const auto& [h1, b1] = mock.requests[0];
    CHECK(h1.at("x-api-key") == "test-key");
    CHECK(b1["model"].toString() == "claude-opus-5-5");
    CHECK(b1["fallbacks"].toString() == "default");
    CHECK(b1["tools"].toArray().size() == kTools);
    CHECK(b1["tools"].toArray().at(0).toObject().contains("input_schema"));
    CHECK(b1["system"].toArray().at(0).toObject()["text"].toString().contains("SigDigger"));
    CHECK(b1["system"].toArray().at(0).toObject()["text"].toString().contains("samples A-B"));
    // The second request carries the whole assistant turn (thinking included) and both tool results.
    const QJsonArray m2 = mock.requests[1].second["messages"].toArray();
    REQUIRE(m2.size() == 3);
    CHECK(m2[1].toObject()["content"].toArray().at(0).toObject()["type"].toString() == "thinking");
    const QJsonArray results = m2[2].toObject()["content"].toArray();
    REQUIRE(results.size() == 2);
    CHECK(results[0].toObject()["tool_use_id"].toString() == "t1");
    CHECK(results[0].toObject()["content"].toString().contains("tab 1 (current)"));
    CHECK(results[1].toObject()["content"].toString().contains("at -250 kHz"));
    CHECK(log.texts.size() == 2);
    CHECK(log.tools.size() == 2);

    // A refusal is reported; the conversation can go on.
    chat.send("Something declined");
    waitIdle(chat);
    REQUIRE(log.notices.size() == 1);
    CHECK(log.notices[0].contains("declined"));
}

TEST_CASE("Chat with an OpenAI-compatible server and the tool-call budget", "[agent][chat]") {
    qputenv("no_proxy", "127.0.0.1,localhost");
    FakeWorkspace ws;
    ws.m_tabs.push_back(tab(1, testSource(), true));
    AgentServer server(ws);
    MockProvider mock;
    mock.replies = {
        R"({"choices":[{"finish_reason":"tool_calls","message":{"role":"assistant","content":null,"tool_calls":[{"id":"c1","type":"function","function":{"name":"list_tabs","arguments":"{}"}},{"id":"c2","type":"function","function":{"name":"tab_summary","arguments":"{\"tab\":1}"}},{"id":"c3","type":"function","function":{"name":"read_samples","arguments":"not json"}}]}}]})",
        R"({"choices":[{"finish_reason":"stop","message":{"role":"assistant","content":"Done."}}]})",
    };
    ChatAgent chat(server);
    ChatSettings s;
    s.provider = ChatSettings::Provider::OpenAICompatible;
    s.baseUrl = mock.url() + "/v1";
    s.model = "local-model";
    s.maxToolCalls = 1;
    chat.setSettings(s);
    ChatLog log;
    log.connect(chat);
    chat.send("Look");
    waitIdle(chat);
    INFO(log.errors.join("\n").toStdString());
    REQUIRE(mock.requests.size() == 2);
    const QJsonObject b1 = mock.requests[0].second;
    CHECK(b1["model"].toString() == "local-model");
    CHECK(b1["messages"].toArray().at(0).toObject()["role"].toString() == "system");
    CHECK(b1["tools"].toArray().at(0).toObject()["function"].toObject().contains("parameters"));
    const QJsonArray m2 = mock.requests[1].second["messages"].toArray();
    REQUIRE(m2.size() == 6); // system, user, assistant, three tool results
    CHECK(m2[3].toObject()["role"].toString() == "tool");
    CHECK(m2[3].toObject()["content"].toString().contains("tab 1"));
    CHECK(m2[4].toObject()["content"].toString().contains("budget"));
    CHECK(m2[5].toObject()["content"].toString().contains("not a valid JSON"));
    CHECK(log.texts == QStringList{"Done."});
}

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    return Catch::Session().run(argc, argv);
}
