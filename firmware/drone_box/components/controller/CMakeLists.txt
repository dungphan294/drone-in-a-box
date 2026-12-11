idf_component_register(SRCS "controller.c"
                    INCLUDE_DIRS "include"
                    REQUIRES command actuator limit_switch positioner secrets stepper_motor)
