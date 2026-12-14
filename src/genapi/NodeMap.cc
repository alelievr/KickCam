#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <string>
#include <utility>

#include "kickcam/Error.h"
#include "kickcam/genapi/NodeMap.h"
#include "genapi/NodeBase.h"
#include "genapi/Number.h"

namespace kickcam::genapi
{
    NodeMap::NodeMap()
        : evaluation_{std::make_unique<Evaluation>()}
    {
    }

    NodeMap::NodeMap(NodeMap&&) noexcept = default;
    NodeMap& NodeMap::operator=(NodeMap&&) noexcept = default;
    NodeMap::~NodeMap() = default;

    SchemaVersion NodeMap::schema_version() const
    {
        return schema_version_;
    }

    namespace
    {
        result<void> named(result<void> done, std::string_view feature, std::string_view text)
        {
            if (not done)
            {
                return std::unexpected(Error{done.error().code, std::format("{}={}: {}", feature, text, done.error().message())});
            }
            return {};
        }

        std::unexpected<Error> unparsed(Node const& feature, std::string_view text, std::string_view kind)
        {
            return make_unexpected(Errc::invalid_value, std::format("{}: {} is not {}", feature.name(), text, kind));
        }

        bool decimal(std::string_view digits)
        {
            return std::ranges::all_of(digits, [](char c) { return c >= '0' and c <= '9'; });
        }

        // The integer a decimal text such as 12.0 or 1.5e3 denotes exactly, without rounding through a double:
        // out_of_range for a fraction or an overflow, invalid_value for other syntax.
        result<int64_t> exact_integer(std::string_view text)
        {
            std::string digits;
            if (text.starts_with('-'))
            {
                digits = "-";
            }
            if (text.starts_with('-') or text.starts_with('+'))
            {
                text.remove_prefix(1);
            }
            std::size_t const e = text.find_first_of("eE");
            int64_t exponent = 0;
            if (e != std::string_view::npos)
            {
                std::string_view power = text.substr(e + 1);
                if (power.starts_with('+'))
                {
                    power.remove_prefix(1);
                }
                auto const parsed = std::from_chars(power.data(), power.data() + power.size(), exponent);
                if (power.empty() or parsed.ptr != power.data() + power.size() or parsed.ec != std::errc{})
                {
                    return make_unexpected(Errc::invalid_value);
                }
            }
            std::string_view const mantissa = text.substr(0, e);
            std::size_t const point = mantissa.find('.');
            std::string_view const whole = mantissa.substr(0, point);
            std::string_view fraction;
            if (point != std::string_view::npos)
            {
                fraction = mantissa.substr(point + 1);
            }
            if ((whole.empty() and fraction.empty()) or not decimal(whole) or not decimal(fraction))
            {
                return make_unexpected(Errc::invalid_value);
            }
            std::string significant{whole};
            significant += fraction;
            significant.erase(0, std::min(significant.find_first_not_of('0'), significant.size()));
            if (significant.empty())
            {
                return 0;
            }
            // Keeps the subtraction below from overflowing: a text this long cannot exist.
            if (exponent < -(int64_t{1} << 40) or exponent > (int64_t{1} << 40))
            {
                return make_unexpected(Errc::out_of_range);
            }
            exponent -= static_cast<int64_t>(fraction.size());
            while (exponent < 0 and significant.back() == '0')
            {
                significant.pop_back();
                ++exponent;
            }
            if (exponent < 0 or static_cast<int64_t>(significant.size()) + exponent > 19)
            {
                return make_unexpected(Errc::out_of_range);
            }
            significant.append(static_cast<std::size_t>(exponent), '0');
            return to_int(digits + significant);
        }
    }

    result<void> set_number(Node& feature, double value)
    {
        if (auto* real = dynamic_cast<Float*>(&feature))
        {
            return real->set(value);
        }
        auto* integer = dynamic_cast<Integer*>(&feature);
        if (integer == nullptr)
        {
            return make_unexpected(Errc::not_available, std::format("{} is not an integer or float", feature.name()));
        }
        // Bounds that keep the conversion exact. NaN fails the first comparison.
        if (not (std::trunc(value) == value and value >= -0x1p63 and value < 0x1p63))
        {
            return make_unexpected(Errc::out_of_range, std::format("{} {} is not an integer", feature.name(), value));
        }
        return integer->set(static_cast<int64_t>(value));
    }

    result<void> set_from_text(Node& feature, std::string_view text)
    {
        result<void> done = make_unexpected(Errc::not_available);
        if (auto* integer = dynamic_cast<Integer*>(&feature))
        {
            auto value = to_int(text);
            if (not value and value.error() == Errc::invalid_value and to_double(text))
            {
                value = exact_integer(text);
            }
            if (value)
            {
                done = integer->set(*value);
            }
            else if (value.error() == Errc::out_of_range)
            {
                done = make_unexpected(Errc::out_of_range, std::format("{} {} is not an int64 integer", feature.name(), text));
            }
            else
            {
                return unparsed(feature, text, "an integer");
            }
        }
        else if (auto* real = dynamic_cast<Float*>(&feature))
        {
            auto value = to_double(text);
            if (not value)
            {
                return unparsed(feature, text, "a number");
            }
            done = real->set(*value);
        }
        else if (auto* boolean = dynamic_cast<Boolean*>(&feature))
        {
            bool const value = text == "1" or text == "true" or text == "True";
            if (not value and text != "0" and text != "false" and text != "False")
            {
                return unparsed(feature, text, "a boolean");
            }
            done = boolean->set(value);
        }
        else if (auto* enumeration = dynamic_cast<Enumeration*>(&feature))
        {
            done = enumeration->set(text);
        }
        else if (auto* string = dynamic_cast<String*>(&feature))
        {
            done = string->set(text);
        }
        else if (auto* command = dynamic_cast<Command*>(&feature))
        {
            done = command->execute();
        }
        return named(std::move(done), feature.name(), text);
    }

    result<void> set_from_text(NodeMap& map, std::string_view feature, std::string_view text)
    {
        if (auto* node = map.get(feature))
        {
            return set_from_text(*node, text);
        }
        return named(make_unexpected(Errc::not_available), feature, text);
    }

    result<std::string> to_text(Node const& feature)
    {
        auto text = [](auto const& value) { return std::format("{}", value); };
        if (auto* integer = dynamic_cast<Integer const*>(&feature))
        {
            return integer->get().transform(text);
        }
        if (auto* real = dynamic_cast<Float const*>(&feature))
        {
            return real->get().transform(text);
        }
        if (auto* boolean = dynamic_cast<Boolean const*>(&feature))
        {
            return boolean->get().transform(text);
        }
        if (auto* enumeration = dynamic_cast<Enumeration const*>(&feature))
        {
            return enumeration->get().transform(text);
        }
        if (auto* string = dynamic_cast<String const*>(&feature))
        {
            return string->get();
        }
        return make_unexpected(Errc::not_available, std::format("{}: not an integer, float, boolean, enumeration or string", feature.name()));
    }
}
