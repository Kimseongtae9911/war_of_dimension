#include "PeerTls.h"
#include <algorithm>
#include <bcrypt.h>
#include <wincrypt.h>

#pragma comment(lib, "Secur32.lib")
#pragma comment(lib, "Crypt32.lib")

namespace wod::core
{
namespace
{
constexpr size_t MaxTlsInput = 128 * 1024;

struct FreeCertificate
{
    void operator()(PCCERT_CONTEXT _certificate) const { CertFreeCertificateContext(_certificate); }
};

using Certificate = std::unique_ptr<const CERT_CONTEXT, FreeCertificate>;

Certificate FindCertificate(const PeerCertificatePin& _pin)
{
    const auto store = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0,
        CERT_SYSTEM_STORE_CURRENT_USER | CERT_STORE_READONLY_FLAG | CERT_STORE_OPEN_EXISTING_FLAG, L"MY");
    if (!store)
        throw std::runtime_error("Peer TLS could not open the current user's Personal certificate store");

    auto bytes = _pin;
    CRYPT_HASH_BLOB hash{static_cast<DWORD>(bytes.size()), bytes.data()};
    Certificate certificate(CertFindCertificateInStore(store, X509_ASN_ENCODING, 0, CERT_FIND_SHA256_HASH, &hash, nullptr));
    CertCloseStore(store, 0);
    if (!certificate || CertVerifyTimeValidity(nullptr, certificate->pCertInfo) != 0)
        throw std::invalid_argument("Peer TLS local certificate is missing or outside its validity period");

    return certificate;
}

void Acquire(CredHandle& _handle, PCCERT_CONTEXT _cert, bool _server)
{
    TLS_PARAMETERS protocols{};
    protocols.grbitDisabledProtocols = SP_PROT_SSL2 | SP_PROT_SSL3 | SP_PROT_TLS1_0 | SP_PROT_TLS1_1 | SP_PROT_TLS1_3;
    SCH_CREDENTIALS parameters{};
    parameters.dwVersion = SCH_CREDENTIALS_VERSION;
    parameters.cCreds = 1;
    parameters.paCred = &_cert;
    parameters.cTlsParameters = 1;
    parameters.pTlsParameters = &protocols;
    parameters.dwFlags = SCH_USE_STRONG_CRYPTO;
    parameters.dwFlags |= _server ? SCH_CRED_NO_SYSTEM_MAPPER | SCH_CRED_DISABLE_RECONNECTS :
        SCH_CRED_NO_DEFAULT_CREDS | SCH_CRED_MANUAL_CRED_VALIDATION;

    TimeStamp expiration{};
    const auto result = AcquireCredentialsHandleW(nullptr, const_cast<wchar_t*>(UNISP_NAME_W),
        _server ? SECPKG_CRED_INBOUND : SECPKG_CRED_OUTBOUND, nullptr, &parameters, nullptr, nullptr, &_handle, &expiration);
    if (result != SEC_E_OK)
        throw std::runtime_error("Peer TLS could not acquire Schannel credentials, status=" + std::to_string(result));
}

bool PermitsUsage(PCCERT_CONTEXT _certificate, const char* _oid)
{
    DWORD size = 0;
    if (!CertGetEnhancedKeyUsage(_certificate, CERT_FIND_EXT_ONLY_ENHKEY_USAGE_FLAG, nullptr, &size) || !size)
        return false;

    std::vector<unsigned char> buffer(size);
    auto* usage = reinterpret_cast<CERT_ENHKEY_USAGE*>(buffer.data());
    if (!CertGetEnhancedKeyUsage(_certificate, CERT_FIND_EXT_ONLY_ENHKEY_USAGE_FLAG, usage, &size) || !usage->cUsageIdentifier)
        return false;

    return std::ranges::any_of(std::span(usage->rgpszUsageIdentifier, usage->cUsageIdentifier),
        [_oid](const char* _candidate) { return std::strcmp(_candidate, _oid) == 0; });
}

size_t ExtraBytes(std::span<const SecBuffer> _buffers)
{
    const auto found = std::ranges::find_if(_buffers, [](const auto& _buffer) { return _buffer.BufferType == SECBUFFER_EXTRA; });

    return found == _buffers.end() ? 0 : found->cbBuffer;
}
}

PeerTlsCredentials::Credential::Credential()
{
    SecInvalidateHandle(&m_handle);
}

PeerTlsCredentials::Credential::~Credential()
{
    if (SecIsValidHandle(&m_handle))
        FreeCredentialsHandle(&m_handle);
}

PeerTlsCredentials::PeerTlsCredentials(const PeerCertificatePin& _local, bool _accept, bool _connect)
{
    const auto certificate = FindCertificate(_local);
    if (_accept)
    {
        if (!PermitsUsage(certificate.get(), szOID_PKIX_KP_SERVER_AUTH))
            throw std::invalid_argument("Peer TLS listener certificate requires the Server Authentication EKU");

        Acquire(m_inbound.m_handle, certificate.get(), true);
    }

    if (_connect)
    {
        if (!PermitsUsage(certificate.get(), szOID_PKIX_KP_CLIENT_AUTH))
            throw std::invalid_argument("Peer TLS dialer certificate requires the Client Authentication EKU");

        Acquire(m_outbound.m_handle, certificate.get(), false);
    }
}

PeerTlsStream::PeerTlsStream(PeerTlsCredentials& _credentials, bool _server, std::vector<PeerCertificatePin> _expectedPins)
    : m_credentials(_credentials.ForDirection(_server)), m_server(_server), m_expectedPins(std::move(_expectedPins))
{
    SecInvalidateHandle(&m_context);
}

PeerTlsStream::~PeerTlsStream()
{
    if (SecIsValidHandle(&m_context))
        DeleteSecurityContext(&m_context);
}

bool PeerTlsStream::Start(WireQueue& _output)
{
    return m_server || Handshake(_output);
}

bool PeerTlsStream::Receive(std::span<const char> _wire, std::vector<char>& _plain, WireQueue& _output)
{
    if (_wire.size() > MaxTlsInput - m_input.size())
        return false;

    m_input.insert(m_input.end(), _wire.begin(), _wire.end());
    while (!m_ready && !m_input.empty())
    {
        const auto size = m_input.size();
        if (!Handshake(_output))
            return false;

        if (m_input.size() == size)
            break;
    }

    return !m_ready || Decrypt(_plain);
}

bool PeerTlsStream::Handshake(WireQueue& _output)
{
    SecBuffer input[]{{static_cast<ULONG>(m_input.size()), SECBUFFER_TOKEN, m_input.data()}, {0, SECBUFFER_EMPTY, nullptr}};
    SecBufferDesc incoming{SECBUFFER_VERSION, static_cast<ULONG>(std::size(input)), input};
    SecBuffer token{0, SECBUFFER_TOKEN, nullptr};
    SecBufferDesc outgoing{SECBUFFER_VERSION, 1, &token};
    auto* existing = SecIsValidHandle(&m_context) ? &m_context : nullptr;
    TimeStamp expiration{};
    ULONG attributes = 0;
    if (m_server)
    {
        constexpr ULONG flags = ASC_REQ_SEQUENCE_DETECT | ASC_REQ_REPLAY_DETECT | ASC_REQ_CONFIDENTIALITY |
            ASC_REQ_ALLOCATE_MEMORY | ASC_REQ_STREAM | ASC_REQ_MUTUAL_AUTH;
        m_error = AcceptSecurityContext(&m_credentials, existing, &incoming, flags, SECURITY_NATIVE_DREP,
            &m_context, &outgoing, &attributes, &expiration);
    }
    else
    {
        constexpr ULONG flags = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY |
            ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM | ISC_REQ_MANUAL_CRED_VALIDATION | ISC_REQ_USE_SUPPLIED_CREDS;
        m_error = InitializeSecurityContextW(&m_credentials, existing, nullptr, flags, 0, SECURITY_NATIVE_DREP,
            m_input.empty() ? nullptr : &incoming, 0, &m_context, &outgoing, &attributes, &expiration);
    }

    const std::unique_ptr<void, decltype(&FreeContextBuffer)> tokenOwner(token.pvBuffer, &FreeContextBuffer);
    if (m_error == SEC_E_INCOMPLETE_MESSAGE)
        return true;

    if (m_error != SEC_E_OK && m_error != SEC_I_CONTINUE_NEEDED)
        return false;

    if (token.cbBuffer)
    {
        const auto* bytes = static_cast<const char*>(token.pvBuffer);
        _output.emplace_back(bytes, bytes + token.cbBuffer);
    }

    const auto retained = ExtraBytes(input);
    if (retained > m_input.size())
        return false;

    m_input.erase(m_input.begin(), m_input.end() - retained);
    if (m_error == SEC_E_OK)
    {
        const auto confidentiality = m_server ? ASC_RET_CONFIDENTIALITY : ISC_RET_CONFIDENTIALITY;
        if (!(attributes & confidentiality) || !VerifyPeer())
            return false;

        m_ready = true;
    }

    return true;
}

bool PeerTlsStream::VerifyPeer()
{
    PCCERT_CONTEXT remote = nullptr;
    m_error = QueryContextAttributesW(&m_context, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &remote);
    if (m_error != SEC_E_OK)
        return false;

    const Certificate certificate(remote);
    if (!certificate || CertVerifyTimeValidity(nullptr, certificate->pCertInfo) != 0 ||
        !PermitsUsage(certificate.get(), m_server ? szOID_PKIX_KP_CLIENT_AUTH : szOID_PKIX_KP_SERVER_AUTH))
    {
        m_error = SEC_E_CERT_UNKNOWN;
        return false;
    }

    DWORD size = static_cast<DWORD>(m_remotePin.size());
    if (!CryptHashCertificate2(BCRYPT_SHA256_ALGORITHM, 0, nullptr, certificate->pbCertEncoded,
            certificate->cbCertEncoded, m_remotePin.data(), &size) || size != m_remotePin.size() ||
        std::ranges::find(m_expectedPins, m_remotePin) == m_expectedPins.end())
    {
        m_error = SEC_E_UNTRUSTED_ROOT;
        return false;
    }

    m_error = QueryContextAttributesW(&m_context, SECPKG_ATTR_STREAM_SIZES, &m_sizes);

    return m_error == SEC_E_OK && m_sizes.cbMaximumMessage != 0;
}

bool PeerTlsStream::Decrypt(std::vector<char>& _plain)
{
    while (!m_input.empty())
    {
        SecBuffer buffers[]{{static_cast<ULONG>(m_input.size()), SECBUFFER_DATA, m_input.data()},
            {0, SECBUFFER_EMPTY, nullptr}, {0, SECBUFFER_EMPTY, nullptr}, {0, SECBUFFER_EMPTY, nullptr}};
        SecBufferDesc incoming{SECBUFFER_VERSION, static_cast<ULONG>(std::size(buffers)), buffers};
        m_error = DecryptMessage(&m_context, &incoming, 0, nullptr);
        if (m_error == SEC_E_INCOMPLETE_MESSAGE)
            return true;

        if (m_error != SEC_E_OK)
            return false;

        for (const auto& buffer : buffers)
        {
            if (buffer.BufferType == SECBUFFER_DATA && buffer.cbBuffer)
            {
                const auto* bytes = static_cast<const char*>(buffer.pvBuffer);
                _plain.insert(_plain.end(), bytes, bytes + buffer.cbBuffer);
            }
        }

        const auto retained = ExtraBytes(buffers);
        if (retained >= m_input.size())
            return false;

        m_input.erase(m_input.begin(), m_input.end() - retained);
    }

    return true;
}

std::vector<char> PeerTlsStream::Encrypt(std::span<const char> _plain)
{
    if (!m_ready)
        return {};

    std::vector<char> wire;
    while (!_plain.empty())
    {
        const auto size = static_cast<ULONG>((std::min)(_plain.size(), static_cast<size_t>(m_sizes.cbMaximumMessage)));
        std::vector<char> record(m_sizes.cbHeader + size + m_sizes.cbTrailer);
        auto* message = record.data() + m_sizes.cbHeader;
        std::memcpy(message, _plain.data(), size);
        SecBuffer buffers[]{{m_sizes.cbHeader, SECBUFFER_STREAM_HEADER, record.data()}, {size, SECBUFFER_DATA, message},
            {m_sizes.cbTrailer, SECBUFFER_STREAM_TRAILER, message + size}, {0, SECBUFFER_EMPTY, nullptr}};
        SecBufferDesc outgoing{SECBUFFER_VERSION, static_cast<ULONG>(std::size(buffers)), buffers};
        m_error = EncryptMessage(&m_context, 0, &outgoing, 0);
        if (m_error != SEC_E_OK)
            return {};

        for (const auto& buffer : buffers)
        {
            if (buffer.cbBuffer)
            {
                const auto* bytes = static_cast<const char*>(buffer.pvBuffer);
                wire.insert(wire.end(), bytes, bytes + buffer.cbBuffer);
            }
        }

        _plain = _plain.subspan(size);
    }

    return wire;
}
}
