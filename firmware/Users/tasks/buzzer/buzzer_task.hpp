#ifndef INC_4PI_BUZZER_TASK_HPP
#define INC_4PI_BUZZER_TASK_HPP

#ifdef __cplusplus
namespace buzzer_task
{
    void setBootReady(bool ready);
}
extern "C" {
#endif

void StartBuzzerTask(void* argument);

#ifdef __cplusplus
}
#endif

#endif //INC_4PI_BUZZER_TASK_HPP
