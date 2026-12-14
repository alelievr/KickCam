#include "kickcam/Parameters.h"

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <unordered_set>

namespace kickcam
{
    namespace
    {
        constexpr std::array<std::string_view, 4> DEVICE_PREFIXES{"Device", "Gev", "TL", "UserSet"};

        bool kept(genapi::Node& node)
        {
            if (dynamic_cast<genapi::Command*>(&node) != nullptr or dynamic_cast<genapi::Register*>(&node) != nullptr)
            {
                return false;
            }
            for (std::string_view prefix : DEVICE_PREFIXES)
            {
                if (node.name().starts_with(prefix))
                {
                    return false;
                }
            }
            return true;
        }

        // A feature whose bounds, entries or access depend on another can succeed once that one is written. Any other
        // failure, such as a timeout after a command took effect, is final: a retry could repeat the operation.
        bool may_depend(Error const& error)
        {
            return error == Errc::out_of_range or error == Errc::invalid_value or error == Errc::not_writable
                   or error == Errc::not_available or error == Errc::locked;
        }

        Error named(genapi::Node const& node, Error const& error)
        {
            return Error{error.code, std::format("{}: {}", node.name(), error.message())};
        }
    }

    result<Setting> setting_of(std::string_view text)
    {
        auto const equal = text.find('=');
        if (equal == std::string_view::npos or equal == 0)
        {
            return make_unexpected(Errc::invalid_value, std::format("{}: expected FEATURE=VALUE", text));
        }
        return Setting{std::string{text.substr(0, equal)}, std::string{text.substr(equal + 1)}};
    }

    ParameterSnapshot read_parameters(genapi::NodeMap& features)
    {
        ParameterSnapshot parameters;
        auto const* root = features.get<genapi::Category>("Root");
        if (root == nullptr)
        {
            return parameters;
        }
        struct Level
        {
            genapi::Category const* category;
            std::size_t next;
        };
        std::vector<Level> path{{root, 0}};
        std::unordered_set<genapi::Node const*> seen{root};
        while (not path.empty())
        {
            Level& level = path.back();
            if (level.next == level.category->features().size())
            {
                path.pop_back();
                continue;
            }
            genapi::Node* node = level.category->features()[level.next];
            ++level.next;
            if (not seen.insert(node).second)
            {
                continue;
            }
            if (auto const* sub = dynamic_cast<genapi::Category const*>(node))
            {
                path.push_back({sub, 0});
                continue;
            }
            if (not kept(*node))
            {
                continue;
            }
            auto access = node->access();
            if (not access)
            {
                parameters.errors.push_back(named(*node, access.error()));
                continue;
            }
            if (*access != genapi::Access::RW)
            {
                continue;
            }
            auto text = genapi::to_text(*node);
            if (not text)
            {
                parameters.errors.push_back(named(*node, text.error()));
            }
            else if (not text->contains('\n'))
            {
                parameters.settings.push_back({node->name(), std::move(*text)});
            }
        }
        return parameters;
    }

    std::vector<Error> write_parameters(genapi::NodeMap& features, std::span<Setting const> settings)
    {
        std::vector<Setting const*> pending;
        for (Setting const& setting : settings)
        {
            pending.push_back(&setting);
        }
        std::vector<Error> final;
        std::vector<Error> errors;
        while (true)
        {
            errors.clear();
            std::vector<Setting const*> failed;
            bool wrote = false;
            for (Setting const* setting : pending)
            {
                auto written = genapi::set_from_text(features, setting->feature, setting->value);
                if (written)
                {
                    wrote = true;
                }
                else if (may_depend(written.error()))
                {
                    failed.push_back(setting);
                    errors.push_back(std::move(written.error()));
                }
                else
                {
                    final.push_back(std::move(written.error()));
                }
            }
            if (failed.empty() or not wrote)
            {
                final.insert(final.end(), std::make_move_iterator(errors.begin()), std::make_move_iterator(errors.end()));
                return final;
            }
            pending = std::move(failed);
        }
    }

    std::string format_settings(std::span<Setting const> settings)
    {
        std::string text;
        for (Setting const& setting : settings)
        {
            text += std::format("{}={}\n", setting.feature, setting.value);
        }
        return text;
    }

    result<std::vector<Setting>> parse_settings(std::string_view text)
    {
        std::vector<Setting> settings;
        std::size_t number = 0;
        while (not text.empty())
        {
            ++number;
            std::size_t const end = text.find('\n');
            std::string_view line = text.substr(0, end);
            text.remove_prefix(std::min(end, text.size() - 1) + 1);
            if (line.ends_with('\r'))
            {
                line.remove_suffix(1);
            }
            if (line.empty() or line.starts_with('#'))
            {
                continue;
            }
            auto setting = setting_of(line);
            if (not setting)
            {
                return make_unexpected(Errc::invalid_value, std::format("line {}: {}", number, setting.error().detail));
            }
            settings.push_back(std::move(*setting));
        }
        return settings;
    }
}
