//
// This file is a part of UERANSIM project.
// Copyright (c) 2023 ALİ GÜNGÖR.
//
// https://github.com/aligungr/UERANSIM/
// See README, LICENSE, and CONTRIBUTING files for licensing details.
//

#include "task.hpp"

#include <sstream>

#include <gnb/app/task.hpp>
#include <gnb/sctp/task.hpp>

namespace nr::gnb
{

static constexpr int TIMER_ID_AMF_RECONNECT = 1;

NgapTask::NgapTask(TaskBase *base)
    : m_base{base}, m_ueNgapIdCounter{}, m_downlinkTeidCounter{}, m_isInitialized{}, m_initialAmfSelectionCursor{}
{
    m_logger = base->logBase->makeUniqueLogger("ngap");
}

void NgapTask::onStart()
{
    for (auto &amfConfig : m_base->config->amfConfigs)
        createAmfContext(amfConfig);
    if (m_amfCtx.empty())
        m_logger->warn("No AMF configuration is provided");

    retryAmfConnections();
}

void NgapTask::onLoop()
{
    auto msg = take();
    if (!msg)
        return;

    switch (msg->msgType)
    {
    case NtsMessageType::GNB_RRC_TO_NGAP: {
        auto &w = dynamic_cast<NmGnbRrcToNgap &>(*msg);
        switch (w.present)
        {
        case NmGnbRrcToNgap::INITIAL_NAS_DELIVERY: {
            handleInitialNasTransport(w.ueId, w.pdu, w.rrcEstablishmentCause, w.sTmsi);
            break;
        }
        case NmGnbRrcToNgap::UPLINK_NAS_DELIVERY: {
            handleUplinkNasTransport(w.ueId, w.pdu);
            break;
        }
        case NmGnbRrcToNgap::RADIO_LINK_FAILURE: {
            handleRadioLinkFailure(w.ueId);
            break;
        }
        }
        break;
    }
    case NtsMessageType::GNB_SCTP: {
        auto &w = dynamic_cast<NmGnbSctp &>(*msg);
        switch (w.present)
        {
        case NmGnbSctp::CONNECTION_FAILURE:
            handleConnectionFailure(w.clientId);
            break;
        case NmGnbSctp::ASSOCIATION_SETUP:
            handleAssociationSetup(w.clientId, w.associationId, w.inStreams, w.outStreams);
            break;
        case NmGnbSctp::RECEIVE_MESSAGE:
            handleSctpMessage(w.clientId, w.stream, w.buffer);
            break;
        case NmGnbSctp::ASSOCIATION_SHUTDOWN:
            handleAssociationShutdown(w.clientId);
            break;
        default:
            m_logger->unhandledNts(*msg);
            break;
        }
        break;
    }
    case NtsMessageType::TIMER_EXPIRED: {
        auto &w = dynamic_cast<NmTimerExpired &>(*msg);
        if (w.timerId == TIMER_ID_AMF_RECONNECT)
            retryAmfConnections();
        break;
    }
    default: {
        m_logger->unhandledNts(*msg);
        break;
    }
    }
}

void NgapTask::onQuit()
{
    for (auto &i : m_ueCtx)
        delete i.second;
    for (auto &i : m_amfCtx)
        delete i.second;
    m_ueCtx.clear();
    m_amfCtx.clear();
}

void NgapTask::requestAmfConnection(NgapAmfContext *amf)
{
    if (amf == nullptr || amf->state != EAmfState::NOT_CONNECTED)
        return;

    amf->state = EAmfState::CONNECTING;

    auto msg = std::make_unique<NmGnbSctp>(NmGnbSctp::CONNECTION_REQUEST);
    msg->clientId = amf->ctxId;
    msg->localAddress = m_base->config->ngapIp;
    msg->localPort = 0;
    msg->remoteAddress = amf->address;
    msg->remotePort = amf->port;
    msg->ppid = sctp::PayloadProtocolId::NGAP;
    msg->associatedTask = this;
    m_base->sctpTask->push(std::move(msg));
}

void NgapTask::retryAmfConnections()
{
    for (auto &amfCtx : m_amfCtx)
        requestAmfConnection(amfCtx.second);

    if (!m_amfCtx.empty() && m_base->config->amfConnectionPolicy.retryDisconnectedAmfs)
        setTimer(TIMER_ID_AMF_RECONNECT, m_base->config->amfConnectionPolicy.retryIntervalMs);
}

bool NgapTask::hasEnoughConnectedAmfsForRadioOn() const
{
    int connectedCount = 0;
    for (auto &amfCtx : m_amfCtx)
    {
        if (amfCtx.second->state == EAmfState::CONNECTED)
            connectedCount++;
    }

    const int configuredMinimum = m_base->config->amfConnectionPolicy.minConnectedAmfsForRadioOn;
    if (configuredMinimum > 0)
        return connectedCount >= configuredMinimum;

    return connectedCount == static_cast<int>(m_amfCtx.size());
}

} // namespace nr::gnb
