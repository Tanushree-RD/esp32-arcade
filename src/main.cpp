#include <Arduino.h>
#include <WiFi.h>
#include <DNSServer.h>
#include <LittleFS.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include <ArduinoJson.h>

// ============================================================================
// Hardware & Network Configuration
// ============================================================================
static constexpr uint8_t LED_PIN = 2;
static constexpr char AP_SSID[] = "ESP32-ARCADE";
static const IPAddress AP_IP(192, 168, 4, 1);
static const IPAddress AP_NETMASK(255, 255, 255, 0);
static constexpr uint16_t DNS_PORT = 53;
static constexpr uint32_t NAV_GRACE_MS = 4500;
static constexpr size_t MAX_WS_MSG_BYTES = 1024;

DNSServer dnsServer;
AsyncWebServer server(80);
AsyncWebSocket ws("/ws");
SemaphoreHandle_t stateMutex = nullptr;

// ============================================================================
// Room, Player Slots & Authoritative Game Timers
// ============================================================================
struct PlayerSlot {
    bool active = false;
    uint32_t wsId = 0;
    String cid = "";
    uint32_t disconnectMs = 0;
    String vote = "";
    String page = "";
    bool ready = false;
    bool rematch = false;
};

static PlayerSlot slots[2];
static uint32_t scores[2] = {0, 0};
static String activeGame = "";
static bool matchEnded = false;

// LED feedback state
static uint32_t strobeUntilMs = 0;
static uint32_t lastLedToggleMs = 0;
static bool ledState = false;

// Bomb Pass (authoritative ESP32 millis() timer)
static bool bombActive = false;
static uint8_t bombHolder = 0;
static uint32_t bombStartMs = 0;
static uint32_t bombDurationMs = 0;
static uint32_t bombExplodeAt = 0;
static uint32_t bombNextBeepMs = 0;
static uint16_t bombPasses = 0;

// Quick Draw (authoritative ESP32 millis() timer)
enum QuickDrawState : uint8_t {
    QD_IDLE = 0,
    QD_WAIT = 1,
    QD_DRAW = 2
};
static QuickDrawState qdState = QD_IDLE;
static uint32_t qdFireAt = 0;

// Balloon Pop Roulette (authoritative ESP32 hidden random threshold)
static bool balloonActive = false;
static uint16_t balloonCount = 0;
static uint16_t balloonLimit = 18;
static uint8_t balloonTurn = 0;

// 3-Game Best-of-3 Tournament state
static bool tournActive = false;
static String tournGames[3];
static uint8_t tournIdx = 0;
static uint8_t tournWins[2] = {0, 0};
static bool tournDone = false;
static String tournChamp = "";

// ============================================================================
// Helpers
// ============================================================================
static inline const char* roleName(int idx) {
    if (idx == 0) return "P1";
    if (idx == 1) return "P2";
    return "SPEC";
}

static void triggerStrobe(uint32_t durationMs) {
    uint32_t until = millis() + durationMs;
    if (until > strobeUntilMs) {
        strobeUntilMs = until;
    }
}

static int findSlotByWsId(uint32_t wsId) {
    for (int i = 0; i < 2; i++) {
        if (slots[i].active && slots[i].wsId == wsId) {
            return i;
        }
    }
    return -1;
}

static int countSpectators() {
    int count = 0;
    for (AsyncWebSocketClient& c : ws.getClients()) {
        if (c.status() != WS_CONNECTED) continue;
        uint32_t id = c.id();
        if (findSlotByWsId(id) < 0) {
            count++;
        }
    }
    return count;
}

static String buildRoomJsonLocked() {
    JsonDocument doc;
    doc["t"] = "room";
    doc["p1"] = slots[0].active;
    doc["p2"] = slots[1].active;
    doc["specs"] = countSpectators();
    doc["v1"] = slots[0].vote;
    doc["v2"] = slots[1].vote;
    doc["r1"] = slots[0].ready;
    doc["r2"] = slots[1].ready;
    doc["s1"] = scores[0];
    doc["s2"] = scores[1];
    doc["g"] = activeGame;
    if (tournActive) {
        JsonObject tr = doc["tourn"].to<JsonObject>();
        tr["active"] = true;
        tr["idx"] = tournIdx;
        tr["w1"] = tournWins[0];
        tr["w2"] = tournWins[1];
        tr["done"] = tournDone;
        tr["champ"] = tournChamp;
    }
    String out;
    serializeJson(doc, out);
    return out;
}

static void recordMatchOutcomeLocked(int winnerIdx) {
    matchEnded = true;
    if (winnerIdx == 0 || winnerIdx == 1) {
        scores[winnerIdx]++;
        triggerStrobe(1500);
        if (tournActive && !tournDone) {
            tournWins[winnerIdx]++;
            if (tournWins[winnerIdx] >= 2 || tournIdx >= 2) {
                tournDone = true;
                tournChamp = (tournWins[0] > tournWins[1]) ? "P1"
                           : (tournWins[1] > tournWins[0] ? "P2" : "DRAW");
            }
        }
    } else {
        triggerStrobe(800);
        if (tournActive && !tournDone && tournIdx >= 2) {
            tournDone = true;
            tournChamp = (tournWins[0] > tournWins[1]) ? "P1"
                       : (tournWins[1] > tournWins[0] ? "P2" : "DRAW");
        }
    }
}

static void safeSendToAll(const String& msg) {
    if (msg.isEmpty()) return;
    for (AsyncWebSocketClient& c : ws.getClients()) {
        if (c.status() == WS_CONNECTED && c.canSend()) {
            c.text(msg);
        }
    }
}

static void safeSendToClientId(uint32_t clientId, const String& msg) {
    if (msg.isEmpty()) return;
    AsyncWebSocketClient* c = ws.client(clientId);
    if (c && c->status() == WS_CONNECTED && c->canSend()) {
        c->text(msg);
    }
}

static void safeRelayExcept(uint32_t senderWsId, const String& msg) {
    if (msg.isEmpty()) return;
    for (AsyncWebSocketClient& c : ws.getClients()) {
        if (c.status() != WS_CONNECTED) continue;
        if (c.id() == senderWsId) continue;
        if (c.canSend()) {
            c.text(msg);
        }
    }
}

static void resetTimersLocked() {
    bombActive = false;
    qdState = QD_IDLE;
    balloonActive = false;
}

static String tryLaunchLocked() {
    if (slots[0].active && slots[1].active &&
        slots[0].ready && slots[1].ready &&
        !slots[0].vote.isEmpty() && slots[0].vote == slots[1].vote) {

        activeGame = slots[0].vote;
        matchEnded = false;
        slots[0].ready = false;
        slots[1].ready = false;
        slots[0].rematch = false;
        slots[1].rematch = false;
        resetTimersLocked();

        JsonDocument launch;
        launch["t"] = "launch";
        launch["g"] = activeGame;
        String out;
        serializeJson(launch, out);
        return out;
    }
    return "";
}

// Assign or reclaim P1 / P2 / SPEC using persistent sessionStorage cid
static int assignPlayerSlotLocked(uint32_t wsId, const String& cid) {
    uint32_t now = millis();

    // Expire stale slots first
    for (int i = 0; i < 2; i++) {
        if (!slots[i].active && !slots[i].cid.isEmpty() && (now - slots[i].disconnectMs > NAV_GRACE_MS)) {
            slots[i].cid = "";
            slots[i].ready = false;
            slots[i].rematch = false;
            slots[i].vote = "";
        }
    }

    // 1. Reclaim slot matching cid
    if (!cid.isEmpty()) {
        for (int i = 0; i < 2; i++) {
            if (slots[i].cid == cid) {
                slots[i].active = true;
                slots[i].wsId = wsId;
                return i;
            }
        }
    }

    // 2. Claim completely empty slot
    for (int i = 0; i < 2; i++) {
        if (!slots[i].active && slots[i].cid.isEmpty()) {
            slots[i].active = true;
            slots[i].wsId = wsId;
            slots[i].cid = cid.isEmpty() ? String(wsId) : cid;
            slots[i].ready = false;
            slots[i].rematch = false;
            return i;
        }
    }

    return -1; // Spectator
}

// ============================================================================
// WebSocket Message Handler
// ============================================================================
static void handleWsMessage(AsyncWebSocketClient* client, uint8_t* data, size_t len) {
    if (len == 0 || len > MAX_WS_MSG_BYTES) return;

    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, data, len);
    if (err) return;

    const char* type = doc["t"];
    if (!type) return;

    uint32_t wsId = client->id();

    String directReply;
    uint32_t directTarget = wsId;
    String broadcastMsg;
    String broadcastMsg2;
    String relayMsg;
    bool skipSenderOnRelay = false;

    xSemaphoreTake(stateMutex, portMAX_DELAY);

    int slotIdx = findSlotByWsId(wsId);

    if (strcmp(type, "hello") == 0) {
        String cid = doc["cid"] | "";
        if (cid.length() > 24) cid = cid.substring(0, 24);
        String page = doc["page"] | "";
        if (page.length() > 24) page = page.substring(0, 24);

        slotIdx = assignPlayerSlotLocked(wsId, cid);
        if (slotIdx >= 0) {
            slots[slotIdx].page = page;
            if (page == "lobby" && !activeGame.isEmpty()) {
                activeGame = "";
                tournActive = false;
                tournDone = false;
                tournChamp = "";
                matchEnded = false;
                slots[0].ready = false;
                slots[1].ready = false;
                slots[0].rematch = false;
                slots[1].rematch = false;
                resetTimersLocked();

                JsonDocument me;
                me["t"] = "match_ended";
                me["reason"] = String(roleName(slotIdx)) + " returned to Lobby";
                serializeJson(me, relayMsg);
                skipSenderOnRelay = true;
            }
        }

        JsonDocument w;
        w["t"] = "welcome";
        w["role"] = roleName(slotIdx);
        w["cid"] = (slotIdx >= 0) ? slots[slotIdx].cid : cid;
        serializeJson(w, directReply);

        broadcastMsg = buildRoomJsonLocked();
    }
    else if (strcmp(type, "m") == 0) {
        // Generic game move / coordinate relay (P1 or P2 only)
        if (slotIdx >= 0) {
            doc["from"] = roleName(slotIdx);
            serializeJson(doc, relayMsg);
            skipSenderOnRelay = true;
        }
    }
    else if (strcmp(type, "vote") == 0 && slotIdx >= 0) {
        String g = doc["g"] | "";
        if (g.length() <= 24) {
            if (slots[slotIdx].vote != g) {
                slots[slotIdx].vote = g;
                slots[slotIdx].ready = false;
            }
            broadcastMsg = buildRoomJsonLocked();
        }
    }
    else if (strcmp(type, "ready") == 0 && slotIdx >= 0) {
        bool r = doc["v"] | false;
        slots[slotIdx].ready = r;
        broadcastMsg2 = tryLaunchLocked();
        broadcastMsg = buildRoomJsonLocked();
    }
    else if (strcmp(type, "join_ready") == 0 && slotIdx >= 0) {
        String g = doc["g"] | "";
        if (!g.isEmpty() && g.length() <= 24) {
            slots[slotIdx].vote = g;
            slots[slotIdx].ready = true;
            broadcastMsg2 = tryLaunchLocked();
            broadcastMsg = buildRoomJsonLocked();
        }
    }
    else if (strcmp(type, "lobby") == 0 && slotIdx >= 0) {
        bool wasMidGame = !activeGame.isEmpty() && !matchEnded;
        activeGame = "";
        tournActive = false;
        tournDone = false;
        tournChamp = "";
        matchEnded = false;
        slots[0].ready = false;
        slots[1].ready = false;
        slots[0].rematch = false;
        slots[1].rematch = false;
        resetTimersLocked();

        JsonDocument lob;
        lob["t"] = "lobby";
        if (wasMidGame) {
            serializeJson(lob, directReply);
            JsonDocument me;
            me["t"] = "match_ended";
            me["reason"] = String(roleName(slotIdx)) + " returned to Lobby";
            serializeJson(me, relayMsg);
            skipSenderOnRelay = true;
        } else {
            serializeJson(lob, broadcastMsg2);
        }
        broadcastMsg = buildRoomJsonLocked();
    }
    else if (strcmp(type, "tourn_start") == 0 && slotIdx >= 0) {
        if (slots[0].active && slots[1].active) {
            JsonArray arr = doc["games"].as<JsonArray>();
            if (arr.size() >= 3) {
                for (int i = 0; i < 3; i++) {
                    tournGames[i] = arr[i] | "tug";
                }
                tournActive = true;
                tournIdx = 0;
                tournWins[0] = 0;
                tournWins[1] = 0;
                tournDone = false;
                tournChamp = "";
                activeGame = tournGames[0];
                matchEnded = false;
                slots[0].ready = false;
                slots[1].ready = false;
                slots[0].rematch = false;
                slots[1].rematch = false;
                resetTimersLocked();

                JsonDocument launch;
                launch["t"] = "launch";
                launch["g"] = activeGame;
                serializeJson(launch, broadcastMsg2);
                broadcastMsg = buildRoomJsonLocked();
            }
        }
    }
    else if (strcmp(type, "tourn_next") == 0 && slotIdx >= 0) {
        if (tournActive && !tournDone && tournIdx < 2) {
            tournIdx++;
            activeGame = tournGames[tournIdx];
            matchEnded = false;
            slots[0].ready = false;
            slots[1].ready = false;
            slots[0].rematch = false;
            slots[1].rematch = false;
            resetTimersLocked();

            JsonDocument launch;
            launch["t"] = "launch";
            launch["g"] = activeGame;
            serializeJson(launch, broadcastMsg2);
            broadcastMsg = buildRoomJsonLocked();
        }
    }
    else if (strcmp(type, "rematch") == 0 && slotIdx >= 0) {
        slots[slotIdx].rematch = true;

        JsonDocument rs;
        rs["t"] = "rematch_state";
        rs["p1"] = slots[0].rematch;
        rs["p2"] = slots[1].rematch;
        serializeJson(rs, broadcastMsg);

        if (slots[0].rematch && slots[1].rematch) {
            slots[0].rematch = false;
            slots[1].rematch = false;
            matchEnded = false;
            resetTimersLocked();
            JsonDocument go;
            go["t"] = "rematch_go";
            serializeJson(go, broadcastMsg2);
        }
    }
    else if (strcmp(type, "reset_scores") == 0 && slotIdx >= 0) {
        scores[0] = 0;
        scores[1] = 0;
        broadcastMsg = buildRoomJsonLocked();
    }
    else if (strcmp(type, "score") == 0 && slotIdx >= 0) {
        const char* w = doc["w"] | "";
        if (strcmp(w, "P1") == 0) {
            recordMatchOutcomeLocked(0);
        } else if (strcmp(w, "P2") == 0) {
            recordMatchOutcomeLocked(1);
        } else if (strcmp(w, "DRAW") == 0) {
            recordMatchOutcomeLocked(-1);
        }
        broadcastMsg = buildRoomJsonLocked();
    }
    // ------------------------------------------------------------------------
    // Authoritative Game 3: Bomb Pass (Hot Potato)
    // ------------------------------------------------------------------------
    else if (strcmp(type, "bomb_start") == 0 && slotIdx >= 0) {
        if (!bombActive && slots[0].active && slots[1].active) {
            bombActive = true;
            bombHolder = (esp_random() & 1) ? 1 : 0;
            bombPasses = 0;
            bombStartMs = millis();
            bombDurationMs = 8000UL + (esp_random() % 12001UL); // Hidden 8..20s
            bombExplodeAt = bombStartMs + bombDurationMs;
            bombNextBeepMs = bombStartMs + 600UL;

            JsonDocument bs;
            bs["t"] = "bomb_state";
            bs["active"] = true;
            bs["holder"] = roleName(bombHolder);
            bs["passes"] = bombPasses;
            serializeJson(bs, broadcastMsg);
        }
    }
    else if (strcmp(type, "bomb_pass") == 0 && slotIdx >= 0) {
        if (bombActive && slotIdx == bombHolder) {
            bombHolder = 1 - bombHolder;
            bombPasses++;

            JsonDocument bs;
            bs["t"] = "bomb_state";
            bs["active"] = true;
            bs["holder"] = roleName(bombHolder);
            bs["passes"] = bombPasses;
            serializeJson(bs, broadcastMsg);
        }
    }
    // ------------------------------------------------------------------------
    // Authoritative Game 9: Quick Draw
    // ------------------------------------------------------------------------
    else if (strcmp(type, "qd_arm") == 0 && slotIdx >= 0) {
        if (qdState == QD_IDLE && slots[0].active && slots[1].active) {
            uint32_t delayMs = 2000UL + (esp_random() % 4001UL); // Hidden 2..6s
            qdState = QD_WAIT;
            qdFireAt = millis() + delayMs;

            JsonDocument qs;
            qs["t"] = "qd_state";
            qs["st"] = "WAIT";
            serializeJson(qs, broadcastMsg);
        }
    }
    else if (strcmp(type, "qd_tap") == 0 && slotIdx >= 0) {
        if (qdState == QD_WAIT) {
            // Early tap forfeit
            qdState = QD_IDLE;
            int winner = 1 - slotIdx;
            recordMatchOutcomeLocked(winner);

            JsonDocument qr;
            qr["t"] = "qd_result";
            qr["res"] = "FOUL";
            qr["loser"] = roleName(slotIdx);
            qr["winner"] = roleName(winner);
            qr["s1"] = scores[0];
            qr["s2"] = scores[1];
            serializeJson(qr, broadcastMsg);
            broadcastMsg2 = buildRoomJsonLocked();
        } else if (qdState == QD_DRAW) {
            uint32_t rxMs = millis() - qdFireAt;
            qdState = QD_IDLE;
            int winner = slotIdx;
            int loser = 1 - slotIdx;
            recordMatchOutcomeLocked(winner);

            JsonDocument qr;
            qr["t"] = "qd_result";
            qr["res"] = "WIN";
            qr["winner"] = roleName(winner);
            qr["loser"] = roleName(loser);
            qr["ms"] = rxMs;
            qr["s1"] = scores[0];
            qr["s2"] = scores[1];
            serializeJson(qr, broadcastMsg);
            broadcastMsg2 = buildRoomJsonLocked();
        }
    }
    // ------------------------------------------------------------------------
    // Authoritative Game: Balloon Pop Roulette
    // ------------------------------------------------------------------------
    else if (strcmp(type, "bal_start") == 0 && slotIdx >= 0) {
        if (!balloonActive && slots[0].active && slots[1].active) {
            balloonActive = true;
            balloonCount = 0;
            balloonLimit = 10 + (esp_random() % 16); // Hidden 10..25 pumps
            balloonTurn = (esp_random() & 1) ? 1 : 0;

            JsonDocument bs;
            bs["t"] = "bal_state";
            bs["active"] = true;
            bs["count"] = balloonCount;
            bs["turn"] = roleName(balloonTurn);
            bs["added"] = 0;
            serializeJson(bs, broadcastMsg);
        }
    }
    else if (strcmp(type, "bal_pump") == 0 && slotIdx >= 0) {
        uint8_t n = doc["n"] | 0;
        if (balloonActive && slotIdx == balloonTurn && n >= 1 && n <= 3) {
            balloonCount += n;
            if (balloonCount >= balloonLimit) {
                balloonActive = false;
                uint8_t loser = slotIdx;
                uint8_t winner = 1 - slotIdx;
                recordMatchOutcomeLocked(winner);
                triggerStrobe(2000);

                JsonDocument pop;
                pop["t"] = "bal_pop";
                pop["loser"] = roleName(loser);
                pop["winner"] = roleName(winner);
                pop["count"] = balloonCount;
                pop["limit"] = balloonLimit;
                pop["s1"] = scores[0];
                pop["s2"] = scores[1];
                serializeJson(pop, broadcastMsg);
                broadcastMsg2 = buildRoomJsonLocked();
            } else {
                balloonTurn = 1 - balloonTurn;
                JsonDocument bs;
                bs["t"] = "bal_state";
                bs["active"] = true;
                bs["count"] = balloonCount;
                bs["turn"] = roleName(balloonTurn);
                bs["added"] = n;
                serializeJson(bs, broadcastMsg);
            }
        }
    }

    xSemaphoreGive(stateMutex);

    if (!directReply.isEmpty()) safeSendToClientId(directTarget, directReply);
    if (skipSenderOnRelay && !relayMsg.isEmpty()) safeRelayExcept(wsId, relayMsg);
    if (!broadcastMsg.isEmpty()) safeSendToAll(broadcastMsg);
    if (!broadcastMsg2.isEmpty()) safeSendToAll(broadcastMsg2);
}

static void onWsEvent(AsyncWebSocket* serverPtr, AsyncWebSocketClient* client,
                      AwsEventType type, void* arg, uint8_t* data, size_t len) {
    if (type == WS_EVT_CONNECT) {
        // Client will send {"t":"hello","cid":"..."} immediately on open
        return;
    }
    else if (type == WS_EVT_DISCONNECT) {
        uint32_t wsId = client->id();
        String roomBroadcast;

        xSemaphoreTake(stateMutex, portMAX_DELAY);
        for (int i = 0; i < 2; i++) {
            if (slots[i].active && slots[i].wsId == wsId) {
                slots[i].active = false;
                slots[i].disconnectMs = millis();
                slots[i].ready = false;
                slots[i].rematch = false;
                roomBroadcast = buildRoomJsonLocked();
            }
        }
        xSemaphoreGive(stateMutex);

        if (!roomBroadcast.isEmpty()) {
            safeSendToAll(roomBroadcast);
        }
    }
    else if (type == WS_EVT_DATA) {
        AwsFrameInfo* info = reinterpret_cast<AwsFrameInfo*>(arg);
        if (info->final && info->index == 0 && info->len == len && info->opcode == WS_TEXT) {
            handleWsMessage(client, data, len);
        }
    }
}

// ============================================================================
// Captive Portal & Static Web Server Setup
// ============================================================================
static void sendPortalRedirect(AsyncWebServerRequest* request) {
    request->redirect("http://192.168.4.1/");
}

static void setupWebServer() {
    ws.onEvent(onWsEvent);
    server.addHandler(&ws);

    // Avoid wasting TCP sockets on missing favicons
    server.on("/favicon.ico", HTTP_GET, [](AsyncWebServerRequest* request) {
        request->send(204);
    });

    // Common OS Captive Portal probe endpoints
    const char* portalProbes[] = {
        "/generate_204",
        "/gen_204",
        "/hotspot-detect.html",
        "/canonical.html",
        "/success.txt",
        "/ncsi.txt",
        "/connecttest.txt",
        "/redirect",
        "/fwlink"
    };
    for (const char* path : portalProbes) {
        server.on(path, HTTP_GET, sendPortalRedirect);
    }

    // Cache shared assets so game transitions only fetch a single lightweight HTML file
    server.serveStatic("/common.css", LittleFS, "/common.css").setCacheControl("public, max-age=3600");
    server.serveStatic("/ws.js", LittleFS, "/ws.js").setCacheControl("public, max-age=3600");
    server.serveStatic("/sfx.js", LittleFS, "/sfx.js").setCacheControl("public, max-age=3600");

    // Serve remaining LittleFS files (lobby & games)
    server.serveStatic("/", LittleFS, "/").setDefaultFile("index.html");

    server.onNotFound(sendPortalRedirect);
    server.begin();
}

// ============================================================================
// LED & Authoritative Timer Updates in loop()
// ============================================================================
static void updateLed(uint32_t now, bool bothConnected) {
    if (now < strobeUntilMs) {
        if (now - lastLedToggleMs >= 60UL) {
            lastLedToggleMs = now;
            ledState = !ledState;
            digitalWrite(LED_PIN, ledState ? HIGH : LOW);
        }
    } else if (bothConnected) {
        if (!ledState) {
            ledState = true;
            digitalWrite(LED_PIN, HIGH);
        }
    } else {
        if (now - lastLedToggleMs >= 700UL) {
            lastLedToggleMs = now;
            ledState = !ledState;
            digitalWrite(LED_PIN, ledState ? HIGH : LOW);
        }
    }
}

static void tickServerLogic(uint32_t now) {
    String msg1;
    String msg2;
    bool bothConnected = false;

    xSemaphoreTake(stateMutex, portMAX_DELAY);

    // 1. Expire disconnected player slots after navigation grace window
    bool expired = false;
    for (int i = 0; i < 2; i++) {
        if (!slots[i].active && !slots[i].cid.isEmpty() && (now - slots[i].disconnectMs > NAV_GRACE_MS)) {
            slots[i].cid = "";
            slots[i].vote = "";
            slots[i].ready = false;
            slots[i].rematch = false;
            expired = true;
        }
    }
    if (expired) {
        if (!activeGame.isEmpty() && !matchEnded) {
            activeGame = "";
            tournActive = false;
            tournDone = false;
            tournChamp = "";
            matchEnded = false;
            resetTimersLocked();

            JsonDocument me;
            me["t"] = "match_ended";
            me["reason"] = "Opponent disconnected";
            serializeJson(me, msg2);
        } else if (bombActive || qdState != QD_IDLE || balloonActive) {
            resetTimersLocked();
        }
        msg1 = buildRoomJsonLocked();
    }

    bothConnected = slots[0].active && slots[1].active;

    // 2. Bomb Pass millis() countdown
    if (bombActive) {
        if ((int32_t)(now - bombExplodeAt) >= 0) {
            bombActive = false;
            uint8_t loser = bombHolder;
            uint8_t winner = 1 - bombHolder;
            recordMatchOutcomeLocked(winner);
            triggerStrobe(2000);

            JsonDocument boom;
            boom["t"] = "bomb_boom";
            boom["loser"] = roleName(loser);
            boom["winner"] = roleName(winner);
            boom["passes"] = bombPasses;
            boom["s1"] = scores[0];
            boom["s2"] = scores[1];
            serializeJson(boom, msg1);
            msg2 = buildRoomJsonLocked();
        } else if ((int32_t)(now - bombNextBeepMs) >= 0) {
            uint32_t rem = bombExplodeAt - now;
            float ratio = (float)rem / (float)bombDurationMs;
            uint8_t lvl = 1;
            uint32_t interval = 750;
            if (ratio < 0.15f)      { lvl = 5; interval = 130; }
            else if (ratio < 0.30f) { lvl = 4; interval = 220; }
            else if (ratio < 0.50f) { lvl = 3; interval = 350; }
            else if (ratio < 0.72f) { lvl = 2; interval = 520; }

            bombNextBeepMs = now + interval;

            JsonDocument bp;
            bp["t"] = "bomb_beep";
            bp["lvl"] = lvl;
            bp["holder"] = roleName(bombHolder);
            serializeJson(bp, msg1);
        }
    }

    // 3. Quick Draw millis() trigger
    if (qdState == QD_WAIT && (int32_t)(now - qdFireAt) >= 0) {
        qdState = QD_DRAW;
        JsonDocument qs;
        qs["t"] = "qd_state";
        qs["st"] = "DRAW";
        serializeJson(qs, msg1);
    }

    xSemaphoreGive(stateMutex);

    if (!msg1.isEmpty()) safeSendToAll(msg1);
    if (!msg2.isEmpty()) safeSendToAll(msg2);
    updateLed(now, bothConnected);
}

// ============================================================================
// Setup & Main Loop
// ============================================================================
void setup() {
    Serial.begin(115200);
    pinMode(LED_PIN, OUTPUT);
    digitalWrite(LED_PIN, LOW);

    stateMutex = xSemaphoreCreateMutex();

    if (!LittleFS.begin(true)) {
        Serial.println("[ERR] LittleFS mount failed!");
    } else {
        Serial.println("[OK] LittleFS mounted.");
    }

    WiFi.mode(WIFI_AP);
    WiFi.softAPConfig(AP_IP, AP_IP, AP_NETMASK);
    WiFi.softAP(AP_SSID, nullptr, 6, 0, 6); // Open AP, channel 6, max 6 stations

    dnsServer.setErrorReplyCode(DNSReplyCode::NoError);
    dnsServer.start(DNS_PORT, "*", AP_IP);

    setupWebServer();

    Serial.print("[OK] ESP32-ARCADE AP ready at http://");
    Serial.println(WiFi.softAPIP());
}

void loop() {
    dnsServer.processNextRequest();

    uint32_t now = millis();
    tickServerLogic(now);

    static uint32_t lastCleanupMs = 0;
    if (now - lastCleanupMs >= 1000UL) {
        lastCleanupMs = now;
        ws.cleanupClients();
    }

    delay(4);
}
