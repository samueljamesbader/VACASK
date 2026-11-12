#define PYBIND11_DETAILED_ERROR_MESSAGES
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <parseroutput.h>
#include <circuit.h>
#include "cmd.h"

namespace py = pybind11;

// vacask.interpreter
void InitInterpreterModule(py::module &m) {
    py::enum_<sim::InterpreterExitStatus>(m, "InterpreterExitStatus")
        .value("OK", sim::InterpreterExitStatus::OK)
        .value("Error", sim::InterpreterExitStatus::Error)
        .value("HardFault", sim::InterpreterExitStatus::HardFault)
        .value("RequestMCExit", sim::InterpreterExitStatus::RequestMCExit)
        .value("EndReached", sim::InterpreterExitStatus::EndReached);

    py::class_<sim::CommandInterpreter>(m, "CommandInterpreter")
        // Runs the control block the parser stored in the tables. The
        // interpreter holds references to the tables (and their control
        // block) and to the circuit, so keep both alive while it lives.
        .def(py::init([](sim::ParserTables &tables, sim::Circuit &circuit) {
                return new sim::CommandInterpreter(tables, tables.control(), circuit);
             }),
             py::arg("tables"), py::arg("circuit"),
             py::keep_alive<1, 2>(), py::keep_alive<1, 3>())
        .def("run",
             [](sim::CommandInterpreter &self, sim::Status &s) {
                 return self.run(0, s);
             },
             py::arg("status"))
        // Elaborates the default toplevel circuit (with the interpreter's
        // options) if it is not elaborated yet, otherwise does nothing.
        .def("defaultElaboration",
             [](sim::CommandInterpreter &self, sim::Status &s) {
                 return self.defaultElaboration(s);
             },
             py::arg("status"));
}
