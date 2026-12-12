#pragma once

#include <ServerCore/PeerManager.h>
#include <Windows.h>
#include <winternl.h>
#define SECURITY_WIN32
#include <security.h>
#define SCHANNEL_USE_BLACKLISTS
#include <schannel.h>

namespace wod::core
{
// One Schannel credential per socket direction, shared by the peer worker's connections.
class PeerTlsCredentials
{
  public:
    PeerTlsCredentials(const PeerCertificatePin& _local, bool _accept, bool _connect);
    CredHandle& ForDirection(bool _server) { return _server ? m_inbound.m_handle : m_outbound.m_handle; }

  private:
    struct Credential
    {
        Credential();
        ~Credential();
        Credential(const Credential&) = delete;
        Credential& operator=(const Credential&) = delete;

        CredHandle m_handle;
    };

    Credential m_inbound;
    Credential m_outbound;
};

class PeerTlsStream
{
  public:
    using WireQueue = std::deque<std::vector<char>>;
    PeerTlsStream(PeerTlsCredentials& _credentials, bool _server, std::vector<PeerCertificatePin> _expectedPins);
    ~PeerTlsStream();
    PeerTlsStream(const PeerTlsStream&) = delete;
    PeerTlsStream& operator=(const PeerTlsStream&) = delete;

    bool Start(WireQueue& _output);
    bool Receive(std::span<const char> _wire, std::vector<char>& _plain, WireQueue& _output);
    std::vector<char> Encrypt(std::span<const char> _plain);
    bool Ready() const { return m_ready; }
    const PeerCertificatePin& RemotePin() const { return m_remotePin; }
    SECURITY_STATUS Error() const { return m_error; }

  private:
    bool Handshake(WireQueue& _output);
    bool VerifyPeer();
    bool Decrypt(std::vector<char>& _plain);

    CredHandle& m_credentials;
    bool m_server;
    CtxtHandle m_context;
    bool m_ready = false;
    SECURITY_STATUS m_error = SEC_E_OK;
    SecPkgContext_StreamSizes m_sizes{};
    const std::vector<PeerCertificatePin> m_expectedPins;
    PeerCertificatePin m_remotePin{};
    std::vector<char> m_input;
};
}
