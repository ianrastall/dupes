// Makes a stand-in for the Recycle Bin out of a function that takes one path.
#pragma once

#include "dupes/recycle_session.hpp"

#include <utility>

template <typename F>
dupes::RecycleSession::Recycler one_by_one(F recycle_one)
{
    return [recycle_one = std::move(recycle_one)](std::span<const std::string> paths,
                                                  const dupes::BeforeRecycling &before,
                                                  const dupes::AfterRecycling &after) mutable {
        for (std::size_t i = 0; i < paths.size(); ++i) {
            const dupes::Go go = before(i);
            if (go == dupes::Go::stop) return;
            if (go == dupes::Go::ahead) after(i, recycle_one(paths[i]));
        }
    };
}
