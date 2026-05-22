//
// This file is a part of UERANSIM project.
// Copyright (c) 2023 ALİ GÜNGÖR.
//
// https://github.com/aligungr/UERANSIM/
// See README, LICENSE, and CONTRIBUTING files for licensing details.
//

#include "task.hpp"

#include <algorithm>
#include <limits>
#include <sstream>

namespace nr::gnb
{

bool NgapTask::amfSupportsSlice(const NgapAmfContext *amf, int32_t requestedSliceType) const
{
    if (requestedSliceType < 0)
        return true;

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
    const bool hasFullGuami = sTmsi.plmn.hasValue();

    for (const auto &servedGuami : amf->servedGuamiList)
    {
        const auto &guami = servedGuami->guami;
        if (guami.amfSetId != sTmsi.amfSetId || guami.amfPointer != sTmsi.amfPointer)
            continue;

        if (!hasFullGuami)
            return true;

        if (guami.plmn == sTmsi.plmn && guami.amfRegionId == sTmsi.amfRegionId)
            return true;
    }

    return false;
}

bool NgapTask::amfServesSet(const NgapAmfContext *amf, const AmfSetKey &amfSet) const
{
    for (const auto &servedGuami : amf->servedGuamiList)
    {
        const auto &guami = servedGuami->guami;
        if (guami.plmn == amfSet.plmn && guami.amfRegionId == amfSet.amfRegionId &&
            guami.amfSetId == amfSet.amfSetId)
            return true;
    }

    return false;
}

std::optional<NgapTask::AmfSetKey> NgapTask::findSharedAmfSet(const std::vector<NgapAmfContext *> &candidates) const
{
    if (candidates.size() < 2 || candidates.front()->servedGuamiList.empty())
        return std::nullopt;

    std::vector<AmfSetKey> candidateSets{};

    for (const auto &servedGuami : candidates.front()->servedGuamiList)
    {
        const auto &guami = servedGuami->guami;
        AmfSetKey key{guami.plmn, guami.amfRegionId, guami.amfSetId};

        auto existing = std::find(candidateSets.begin(), candidateSets.end(), key);
        if (existing == candidateSets.end())
            candidateSets.push_back(key);
    }

    for (const auto &key : candidateSets)
    {
        bool allCandidatesServeSet =
            std::all_of(candidates.begin(), candidates.end(),
                        [this, &key](const NgapAmfContext *amf) { return amfServesSet(amf, key); });
        if (allCandidatesServeSet)
            return key;
    }

    return std::nullopt;
}

NgapAmfContext *NgapTask::selectAmfByRoundRobin(const std::vector<NgapAmfContext *> &candidates)
{
    auto selectionIndex = m_initialAmfSelectionCursor % candidates.size();
    auto *selected = candidates[selectionIndex];
    ++m_initialAmfSelectionCursor;

    m_logger->debug("AMF selection: selected ctx[%d] via round-robin index[%zu]", selected->ctxId, selectionIndex);
    return selected;
}

NgapAmfContext *NgapTask::selectAmfByRelativeCapacity(const std::vector<NgapAmfContext *> &candidates,
                                                      const AmfSetKey &amfSet)
{
    std::vector<NgapAmfContext *> weightedCandidates{};
    int64_t totalCapacity = 0;

    for (auto *amf : candidates)
    {
        if (amf->relativeCapacity <= 0)
            continue;

        if (amf->relativeCapacity > 255)
        {
            m_logger->warn("AMF selection: ignoring invalid relative capacity[%lld] for AMF ctx[%d]",
                           static_cast<long long>(amf->relativeCapacity), amf->ctxId);
            continue;
        }

        weightedCandidates.push_back(amf);
        totalCapacity += amf->relativeCapacity;
    }

    if (weightedCandidates.empty() || totalCapacity == 0)
        return nullptr;

    auto &currentWeights = m_amfSetSelectionCurrent[amfSet];

    for (auto it = currentWeights.begin(); it != currentWeights.end();)
    {
        auto existing =
            std::find_if(weightedCandidates.begin(), weightedCandidates.end(),
                         [it](const NgapAmfContext *amf) { return amf->ctxId == it->first; });
        if (existing == weightedCandidates.end())
            it = currentWeights.erase(it);
        else
            ++it;
    }

    NgapAmfContext *selected = nullptr;
    int64_t selectedCurrentWeight = std::numeric_limits<int64_t>::min();

    for (auto *amf : weightedCandidates)
    {
        auto &currentWeight = currentWeights[amf->ctxId];
        currentWeight += amf->relativeCapacity;

        if (selected == nullptr || currentWeight > selectedCurrentWeight)
        {
            selected = amf;
            selectedCurrentWeight = currentWeight;
        }
    }

    currentWeights[selected->ctxId] -= totalCapacity;

    m_logger->debug(
        "AMF selection: selected ctx[%d] via relative-capacity smooth-wrr set=(mcc=%03d,mnc=%03d,region=%d,set=%d), capacity=%lld,total=%lld",
        selected->ctxId, amfSet.plmn.mcc, amfSet.plmn.mnc, amfSet.amfRegionId, amfSet.amfSetId,
        static_cast<long long>(selected->relativeCapacity), static_cast<long long>(totalCapacity));

    return selected;
}

void NgapTask::resetAmfSelectionState()
{
    m_amfSetSelectionCurrent.clear();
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
                          << " addr=" << amf->address << ":" << amf->port
                          << " capacity=" << amf->relativeCapacity;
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
            m_logger->debug("AMF selection: requested SST[%d], mode=fresh-relative-capacity, candidates=[%s]",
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

        m_logger->warn("AMF selection: no connected AMF matches 5G-S-TMSI set/pointer");
        return nullptr;
    }

    auto sharedAmfSet = findSharedAmfSet(candidates);
    if (sharedAmfSet.has_value())
    {
        auto *selected = selectAmfByRelativeCapacity(candidates, sharedAmfSet.value());
        if (selected != nullptr)
            return selected;

        m_logger->debug("AMF selection: all same-set AMF relative capacities are zero, falling back to round-robin");
    }
    else
    {
        m_logger->debug("AMF selection: no shared AMF Set across candidates, falling back to round-robin");
    }

    return selectAmfByRoundRobin(candidates);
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
