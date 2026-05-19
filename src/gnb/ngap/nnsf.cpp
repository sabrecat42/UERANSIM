//
// This file is a part of UERANSIM project.
// Copyright (c) 2023 ALİ GÜNGÖR.
//
// https://github.com/aligungr/UERANSIM/
// See README, LICENSE, and CONTRIBUTING files for licensing details.
//

#include "task.hpp"

#include <algorithm>
#include <sstream>

namespace nr::gnb
{

bool NgapTask::amfSupportsSlice(const NgapAmfContext *amf, int32_t requestedSliceType) const
{
    for (const auto &plmnSupport : amf->plmnSupportList)
    {
        for (const auto &singleSlice : plmnSupport->sliceSupportList.slices)
        {
            int32_t supportedSliceType = static_cast<int32_t>(singleSlice.sst);
            if (supportedSliceType == requestedSliceType)
                return true;
        }
    }

    return false;
}

bool NgapTask::amfMatchesStmsi(const NgapAmfContext *amf, const GutiMobileIdentity &sTmsi) const
{
    for (const auto &servedGuami : amf->servedGuamiList)
    {
        const auto &guami = servedGuami->guami;
        if (guami.plmn == sTmsi.plmn && guami.amfRegionId == sTmsi.amfRegionId && guami.amfSetId == sTmsi.amfSetId &&
            guami.amfPointer == sTmsi.amfPointer)
            return true;
    }

    return false;
}

NgapAmfContext *NgapTask::selectAmf(int32_t requestedSliceType, const std::optional<GutiMobileIdentity> &sTmsi)
{
    std::vector<NgapAmfContext *> candidates{};

    for (auto &[_, amf] : m_amfCtx)
    {
        if (amf->state != EAmfState::CONNECTED)
            continue;

        if (!amfSupportsSlice(amf, requestedSliceType))
            continue;

        candidates.push_back(amf);
    }

    if (candidates.empty())
    {
        m_logger->debug("AMF selection: no connected AMF candidate for requested SST[%d]", requestedSliceType);
        return nullptr;
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const NgapAmfContext *lhs, const NgapAmfContext *rhs) { return lhs->ctxId < rhs->ctxId; });

    {
        std::ostringstream candidateInfo;
        for (size_t i = 0; i < candidates.size(); ++i)
        {
            auto *amf = candidates[i];
            if (i > 0)
                candidateInfo << ", ";
            candidateInfo << "ctx=" << amf->ctxId << " name=" << (amf->amfName.empty() ? "<unknown>" : amf->amfName)
                          << " addr=" << amf->address << ":" << amf->port;
        }

        if (sTmsi.has_value())
        {
            m_logger->debug(
                "AMF selection: requested SST[%d], mode=stmsi-affine, candidates=[%s], stmsi=(region=%u,set=%d,pointer=%d,tmsi=%08x)",
                requestedSliceType, candidateInfo.str().c_str(), static_cast<unsigned int>(sTmsi->amfRegionId),
                sTmsi->amfSetId, sTmsi->amfPointer, static_cast<uint32_t>(sTmsi->tmsi));
        }
        else
        {
            m_logger->debug("AMF selection: requested SST[%d], mode=fresh-round-robin, candidates=[%s]",
                            requestedSliceType, candidateInfo.str().c_str());
        }
    }

    // Existing UE affinity is encoded in 5G-S-TMSI. Only fully fresh registrations are safe to balance
    // across AMFs that do not share UE state.
    if (sTmsi.has_value())
    {
        for (auto *amf : candidates)
        {
            if (amfMatchesStmsi(amf, *sTmsi))
            {
                m_logger->debug("AMF selection: selected ctx[%d] via 5G-S-TMSI affinity", amf->ctxId);
                return amf;
            }
        }

        m_logger->warn("AMF selection: no GUAMI match for 5G-S-TMSI, falling back to ctx[%d]", candidates.front()->ctxId);
        return candidates.front();
    }

    auto *selected = candidates[m_initialAmfSelectionCursor % candidates.size()];
    auto selectionIndex = m_initialAmfSelectionCursor % candidates.size();
    ++m_initialAmfSelectionCursor;
    m_logger->debug("AMF selection: selected ctx[%d] via round-robin index[%zu]", selected->ctxId, selectionIndex);
    return selected;
}

NgapAmfContext *NgapTask::selectNewAmfForReAllocation(int ueId, int initiatedAmfId, int amfSetId)
{
    (void)ueId;
    (void)amfSetId;

    // UERANSIM currently does not track shared AMF sets or transfer UE-associated state between
    // independent AMFs. Keep the existing AMF binding for re-allocation requests.
    return findAmfContext(initiatedAmfId);
}

} // namespace nr::gnb
