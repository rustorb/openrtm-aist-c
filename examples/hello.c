/* The README's example (built by CMake so it stays correct).
 * SPDX-License-Identifier: LGPL-2.1-or-later */
#include <rtmc/rtmc.h>

static void *create(void *factory_user, rtmc_component *comp) {
  (void)factory_user;
  return comp;
}
static int32_t on_initialize(void *user) {
  rtmc_component_bind_parameter(user, "gain", "1.0");
  return RTMC_RTC_OK;
}
static int32_t on_execute(void *user, int32_t ec_id) {
  (void)user; (void)ec_id;
  return RTMC_RTC_OK;
}

static const rtmc_component_vtable vt = {
  .size = sizeof(rtmc_component_vtable),
  .create = create, .on_initialize = on_initialize, .on_execute = on_execute,
};
static const char *const profile[] = {
  "implementation_id", "Hello", "type_name", "Hello", "max_instance", "1",
  "conf.default.gain", "1.0", NULL };

static void module_init(void *ctx, rtmc_manager *m) {
  (void)ctx;
  rtmc_component *c;
  rtmc_manager_register_factory(m, profile, &vt, NULL);
  rtmc_manager_create_component(m, "Hello", &c);
}

int main(int argc, char **argv) {
  rtmc_manager *m;
  if (rtmc_manager_init(argc, (const char *const *)argv, 0, &m) != RTMC_OK) return 1;
  rtmc_manager_set_module_init(m, module_init, NULL);
  rtmc_manager_activate(m);
  rtmc_manager_run(m, 1);   /* until Ctrl-C or the manager is shut down */
  return 0;
}
