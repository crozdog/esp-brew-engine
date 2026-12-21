#ifndef _MashStep_H_
#define _MashStep_H_

#include <vector>
#include "nlohmann_json.hpp"
using namespace std;
using json = nlohmann::json;

class BoilAddition
{
public:
    string name;
    int timeRemainingMinutes = 0;
    bool alerted = false;
    bool acknowledged = false;

    json to_json() const
    {
        return {
            {"name", this->name},
            {"timeRemainingMinutes", this->timeRemainingMinutes},
            {"alerted", this->alerted},
            {"acknowledged", this->acknowledged},
        };
    }

    void from_json(const json &jsonData)
    {
        this->name = jsonData.value("name", string{});
        this->timeRemainingMinutes = jsonData.value("timeRemainingMinutes", 0);
        this->alerted = jsonData.value("alerted", false);
        this->acknowledged = jsonData.value("acknowledged", false);
    }
};

class MashStep
{
public:
    uint index;
    string name;
    int temperature;
    int stepTime;
    int time;
    bool extendStepTimeIfNeeded; // if true, we extend the step time untit we reach our temperatue
    bool allowBoost;             // if true, we allow boost mode for this step
    bool boil = false;           // if true, use the boil PID profile and heaters
    std::vector<BoilAddition> additions;

    json to_json()
    {

        json jStep;
        jStep["index"] = this->index;
        jStep["name"] = this->name;
        jStep["temperature"] = this->temperature;
        jStep["stepTime"] = this->stepTime;
        jStep["time"] = this->time;
        jStep["extendStepTimeIfNeeded"] = this->extendStepTimeIfNeeded;
        jStep["allowBoost"] = this->allowBoost;
        jStep["boil"] = this->boil;
        json jAdditions = json::array();
        for (const auto &addition : this->additions)
        {
            jAdditions.push_back(addition.to_json());
        }
        jStep["additions"] = jAdditions;

        return jStep;
    }

    void from_json(const json &jsonData, bool defaultBoil = false)
    {
        this->index = jsonData["index"].get<int>();
        this->name = jsonData["name"].get<string>();
        this->temperature = jsonData["temperature"].get<int>();
        this->stepTime = jsonData["stepTime"].get<int>();
        this->time = jsonData["time"].get<int>();
        this->extendStepTimeIfNeeded = jsonData["extendStepTimeIfNeeded"].get<bool>();

        if (jsonData.contains("allowBoost"))
        {
            this->allowBoost = jsonData["allowBoost"].get<bool>();
        }
        else
        {
            this->allowBoost = false;
        }

        if (jsonData.contains("boil") && jsonData["boil"].is_boolean())
        {
            this->boil = jsonData["boil"].get<bool>();
        }
        else
        {
            this->boil = defaultBoil;
        }

        this->additions.clear();
        if (jsonData.contains("additions") && jsonData["additions"].is_array())
        {
            for (const auto &additionData : jsonData["additions"])
            {
                if (!additionData.is_object() ||
                    !additionData.contains("name") ||
                    !additionData["name"].is_string() ||
                    additionData["name"].get<string>().empty() ||
                    !additionData.contains("timeRemainingMinutes") ||
                    !additionData["timeRemainingMinutes"].is_number_integer())
                {
                    continue;
                }

                int timeRemainingMinutes = additionData["timeRemainingMinutes"].get<int>();
                if (timeRemainingMinutes < 0 || timeRemainingMinutes > 1440)
                {
                    continue;
                }

                BoilAddition addition;
                addition.from_json(additionData);
                this->additions.push_back(addition);
            }
        }
    }

protected:
private:
};

#endif
