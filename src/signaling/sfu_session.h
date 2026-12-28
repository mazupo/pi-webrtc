#ifndef SFU_SESSION_H_
#define SFU_SESSION_H_

#include <cstdint>
#include <string>

// What a session needs from the SfuService that owns it.
class SfuLink {
  public:
    // False when there is no connection to the server.
    virtual bool Send(const std::string &data) = 0;
    // Pings the server every `interval_sec`, and reconnects after `timeout_sec` of silence.
    virtual void StartPing(const std::string &frame, bool text, int interval_sec,
                           int timeout_sec) = 0;
    // The server let the device in.
    virtual void OnJoined() = 0;
    // Connects again with a new token.
    virtual void Reconnect(const std::string &reason) = 0;
    // Connects again, unless it does already: then the old media connection no longer matters.
    virtual void OnMediaLost(const std::string &reason) = 0;
    // For while the media is down. Connects again if the server does not answer either, and tells
    // whether it does.
    virtual bool CheckServer() = 0;
    // The media is back after an outage, so the server may be too.
    virtual void OnMediaBack() = 0;
    // Another connection uses this --uid.
    virtual void OnIdInUse() = 0;
    // The viewer in control, or empty.
    virtual void SetController(const std::string &controller) = 0;
    virtual const std::string &controller() const = 0;

  protected:
    ~SfuLink() = default;
};

// Publishes to one SFU backend. The stream goes on while SfuService reconnects.
class SfuSession {
  public:
    virtual ~SfuSession() = default;

    // Where to connect, with the token.
    virtual std::string SocketUrl(const std::string &url, const std::string &token) const = 0;
    virtual void OnOpen() = 0;
    virtual void OnMessage(const std::string &data) = 0;
    virtual void OnSocketClosed(int code) = 0;
    // Stops publishing, and calling the link.
    virtual void Stop() = 0;
    // The publication to keep across a reconnect, or 0.
    virtual uint32_t generation() const = 0;
};

#endif // SFU_SESSION_H_
